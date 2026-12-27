//! NET-L (3.5): relay-side late-fill and L knobs against the recorded
//! evenings, with the merged client fix (L26-FIX O1 + O2) in the model.
//! Simulation only: nothing here is used by the relay or the app.
//!
//! Every station uses the audio-led pacer, layer C's view of substitutes and
//! the client's arm gate; the client fix is on (`lag_arm`, `lag_no_starve`,
//! `audio_compress 0.25`), as merged in v35/int (docs/v35/L26-FIX.md §2).
//!
//! Rooms (the live event log's numbers, slot letters only):
//! - `m2` (26 Nov game 2): host B (RTT 21) and player A;
//! - `m3` (game 3): B 21, C 20 with jitter, D 40, and A;
//! - `m4` (game 4): B 22, C 41, D 20, E 39, and A;
//! - `m8`: seven steady stations and A.
//!
//! `--noisy` gives the steady stations the occasional spikes the log shows
//! (their RTT max 87-256 ms, `wl` 4-15 per game): +40..+120 ms for
//! 0.05-0.3 s, about every 40 s. A's link (`--alink`): `l26` = the L26 model
//! (base 32, exp jitter 12 each way, +100..200 ms clusters every ~20 s);
//! `silent` = the same plus full silences of 0.6-1.5 s about every 90 s
//! (both seen on 26 Nov).
//!
//! ```text
//! cargo run --offline --release --example netl_sim -- table [--rooms m2,m3,m4,m8] [--ls 5,6] [--noisy] [--alink l26|silent]
//!     [--variants base,k1,cap8,cap17,skip17,stale12,stale60,m0]
//! cargo run --offline --release --example netl_sim -- lscan [--room m4] [--noisy]
//! ```

use blt2_net::replaysim::deadline::{run_deadline, ClosePolicy, DeadlineCfg, DeadlineResult, RttEst, SpikeProfile, SpikyLink};
use blt2_net::replaysim::{frame_ms, DelayModel, Pacing, ReplayCfg};
use blt2_net::relay::slowmark::{MarkTracker, WinIn};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

/// The steady stations' RTT p50 (ms) and one-way exp jitter per room.
fn steady(room: &str) -> Vec<(f64, f64)> {
    match room {
        "m3" => vec![(21.0, 0.5), (20.0, 2.0), (40.0, 0.7)],
        "m4" => vec![(22.0, 0.5), (41.0, 0.7), (20.0, 0.5), (39.0, 1.2)],
        "m8" => vec![(21.0, 0.5), (40.0, 0.7), (19.5, 0.5), (38.0, 1.2), (25.0, 0.6), (30.0, 0.8), (22.0, 0.5)],
        _ => vec![(21.0, 0.5)],
    }
}

fn a_clusters() -> SpikeProfile {
    SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.1, 0.4), gap_s: 20.0, extra_ms: (100.0, 200.0) }
}

fn a_silences() -> SpikeProfile {
    // a held link: +1.2..3.0 s of RTT (frac 0.5 each way) for 0.05-0.1 s,
    // i.e. nothing arrives for ~0.6-1.5 s, then a burst
    SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.05, 0.1), gap_s: 90.0, extra_ms: (1200.0, 3000.0) }
}

fn steady_noise() -> SpikeProfile {
    SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.05, 0.3), gap_s: 40.0, extra_ms: (40.0, 120.0) }
}

struct Room {
    ups: Vec<Box<dyn DelayModel>>,
    downs: Vec<Box<dyn DelayModel>>,
    a: usize,
}

fn build(room: &str, seed: u64, secs: f64, noisy: bool, alink: &str) -> Room {
    let mut rng = Rng::derive(seed, 0x4E7);
    let horizon = secs * 1000.0 + 5000.0;
    let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
    let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
    for (rtt, j) in steady(room) {
        let b = (rtt - 2.0 * j).max(1.0) / 2.0;
        let sched = if noisy { steady_noise().schedule(&mut rng, horizon) } else { Vec::new() };
        ups.push(Box::new(SpikyLink::new(&mut rng, b, j, sched.clone(), 0.5)));
        downs.push(Box::new(SpikyLink::new(&mut rng, b, j, sched, 0.5)));
    }
    let mut sched = a_clusters().schedule(&mut rng, horizon);
    if alink == "silent" {
        sched.extend(a_silences().schedule(&mut rng, horizon));
        sched.sort_by(|x, y| x.0.partial_cmp(&y.0).unwrap());
    }
    ups.push(Box::new(SpikyLink::new(&mut rng, 16.0, 12.0, sched.clone(), 0.5)));
    downs.push(Box::new(SpikyLink::new(&mut rng, 16.0, 12.0, sched, 0.5)));
    let a = ups.len() - 1;
    Room { ups, downs, a }
}

/// The merged client (L26-FIX O1 + O2) on the B15 recommended relay.
fn fixed_client(n: usize) -> DeadlineCfg {
    DeadlineCfg {
        visible_only: true,
        audio: vec![true; n],
        arm_gate: true,
        lag_arm: true,
        lag_no_starve: true,
        audio_compress: 0.25,
        ..DeadlineCfg::recommended(Vec::new())
    }
}

/// A relay-side variant on top of the fixed client.
fn variant(name: &str, mut dc: DeadlineCfg) -> DeadlineCfg {
    let f = frame_ms();
    match name {
        "base" => {}
        "k1" => dc.est = RttEst::Smoothed { k: 1.0 },
        "k0" => dc.est = RttEst::Smoothed { k: 0.0 },
        "cap8" => dc.var_cap_ms = 8.0,
        "cap17" => dc.var_cap_ms = f,
        "skip17" => dc.need_skip_var_ms = f,
        "stale8" => dc.max_stale = 8,
        "stale12" => dc.max_stale = 12,
        "stale60" => dc.max_stale = 60,
        "stale90" => dc.max_stale = 90,
        "stale45" => dc.max_stale = 45,
        "m0" => dc.policy = ClosePolicy::Slack { margin_ms: 0.0 },
        "m10" => dc.policy = ClosePolicy::Slack { margin_ms: -10.0 },
        "lockstep" => {
            dc.policy = ClosePolicy::Lockstep;
            dc.max_stale = 0;
        }
        x => panic!("unknown variant {}", x),
    }
    dc
}

struct RowOut {
    a_share: f64,
    a_age: (usize, usize, usize),
    a_press: f64,
    a_stall_min: f64,
    a_speed: f64,
    o_share: f64,
    o_share_max: f64,
    o_age90: usize,
    o_hot10: f64,
    o_hot60: f64,
    o_speed: f64,
    o_wmin: f64,
    o_freeze: u64,
    o_stall_min: f64,
    waits_min: f64,
    a_hot60: f64,
    bad: u64,
    /// B9 marks by the "replaced" rule (speed ~1 everywhere): share of the
    /// windows at level >= 1, per threshold pair of `MARK_T`: A, others
    /// mean, others worst station
    marks: Vec<(f64, f64, f64)>,
}

/// B9 "replaced" thresholds compared (hot, severe): as built 10 / 60.
const MARK_T: [(u64, u64); 4] = [(10, 60), (30, 150), (60, 300), (120, 400)];

/// Share of the windows at level >= 1 of one station, fed only its own
/// substitutes (the relay feeds every aid; levels are per aid).
fn mark_share(win: &[u32], nw: usize, hot: u64, severe: u64) -> f64 {
    let mut t = MarkTracker::with_subst(hot, severe);
    let mut active = [false; 8];
    active[0] = true;
    let mut on = 0usize;
    for w in 0..nw {
        let mut s = [0u64; 8];
        s[0] = win.get(w).copied().unwrap_or(0) as u64;
        t.window(&WinIn { ratio: None, wait_us: [0; 8], subst: Some(s) }, &active);
        if t.levels()[0] >= 1 {
            on += 1;
        }
    }
    on as f64 / nw.max(1) as f64
}

fn hist_q(h: &[u64], p: f64) -> usize {
    let tot: u64 = h.iter().sum();
    if tot == 0 {
        return 0;
    }
    let want = (tot as f64 * p).ceil() as u64;
    let mut acc = 0;
    for (i, &c) in h.iter().enumerate() {
        acc += c;
        if acc >= want {
            return i;
        }
    }
    h.len() - 1
}

fn row(room: &str, l: u32, secs: f64, seeds: u64, noisy: bool, alink: &str, var: &str) -> RowOut {
    let mut rs: Vec<(DeadlineResult, usize)> = Vec::new();
    for seed in 1..=seeds {
        let mut r = build(room, seed, secs, noisy, alink);
        let n = r.ups.len();
        let mut dc = variant(var, fixed_client(n));
        dc.key_seed = seed;
        let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
        rs.push((run_deadline(&cfg, &dc, &mut r.ups, &mut r.downs), r.a));
    }
    let mins = secs / 60.0 * seeds as f64;
    let mut o = RowOut {
        a_share: 0.0,
        a_age: (0, 0, 0),
        a_press: 0.0,
        a_stall_min: 0.0,
        a_speed: 0.0,
        o_share: 0.0,
        o_share_max: 0.0,
        o_age90: 0,
        o_hot10: 0.0,
        o_hot60: 0.0,
        o_speed: 0.0,
        o_wmin: f64::INFINITY,
        o_freeze: 0,
        o_stall_min: 0.0,
        waits_min: 0.0,
        a_hot60: 0.0,
        bad: 0,
        marks: vec![(0.0, 0.0, 0.0); MARK_T.len()],
    };
    let mut ah = vec![0u64; 41];
    let mut oh = vec![0u64; 41];
    let (mut on, mut owins, mut awins) = (0.0f64, 0.0f64, 0.0f64);
    for (r, a) in &rs {
        let sets = r.sets_composed.max(1) as f64;
        let x = &r.stations[*a];
        o.a_share += x.substituted as f64 / sets / seeds as f64;
        o.a_press += x.a_delay_mean / seeds as f64;
        o.a_stall_min += x.stall_frames as f64 / mins;
        o.a_speed += x.speed / seeds as f64;
        for (i, c) in x.sub_age_hist.iter().enumerate() {
            ah[i] += c;
        }
        let nw = (r.frames * frame_ms() / 10_000.0).floor().max(1.0);
        o.a_hot60 += x.win_subst.iter().filter(|&&c| c >= 60).count() as f64;
        let nwu = nw as usize;
        for (k, &(h, sv)) in MARK_T.iter().enumerate() {
            o.marks[k].0 += mark_share(&x.win_subst, nwu, h, sv) / seeds as f64;
            let mut worst = 0.0f64;
            let mut sum = 0.0f64;
            let mut cnt = 0.0f64;
            for (i, g) in r.stations.iter().enumerate() {
                if i != *a {
                    let m = mark_share(&g.win_subst, nwu, h, sv);
                    worst = worst.max(m);
                    sum += m;
                    cnt += 1.0;
                }
            }
            o.marks[k].1 += sum / cnt.max(1.0) / seeds as f64;
            o.marks[k].2 = o.marks[k].2.max(worst);
        }
        awins += nw;
        o.waits_min += r.cap_waits as f64 / mins;
        o.bad += r.seq_asserts + r.seq_errors + r.subst_seed_bad + r.all_substitute_sets;
        for (i, g) in r.stations.iter().enumerate() {
            if i == *a {
                continue;
            }
            let sh = g.substituted as f64 / sets;
            o.o_share += sh;
            o.o_share_max = o.o_share_max.max(sh);
            on += 1.0;
            for (j, c) in g.sub_age_hist.iter().enumerate() {
                oh[j] += c;
            }
            o.o_hot10 += g.win_subst.iter().filter(|&&c| c >= 10).count() as f64;
            o.o_hot60 += g.win_subst.iter().filter(|&&c| c >= 60).count() as f64;
            owins += nw;
            o.o_speed += g.speed;
            o.o_wmin = o.o_wmin.min(g.win_min);
            o.o_freeze = o.o_freeze.max(g.longest_freeze);
            o.o_stall_min += g.stall_frames as f64 / mins;
        }
    }
    o.a_age = (hist_q(&ah, 0.5), hist_q(&ah, 0.9), ah.iter().rposition(|&c| c > 0).unwrap_or(0));
    o.o_age90 = hist_q(&oh, 0.9);
    o.o_share /= on.max(1.0);
    o.o_speed /= on.max(1.0);
    o.o_stall_min /= on.max(1.0);
    o.o_hot10 /= owins.max(1.0);
    o.o_hot60 /= owins.max(1.0);
    o.a_hot60 /= awins.max(1.0);
    o
}

fn header() {
    println!(
        "{:<4} {:>2} {:<8} | {:>6} {:>9} {:>6} {:>6} {:>6} | {:>6} {:>6} {:>4} {:>6} {:>6} | {:>7} {:>7} {:>4} {:>6} | {:>7} {:>6} {:>3}",
        "room", "L", "variant", "A sub", "A age50/90/mx", "Apress", "Astl/m", "Ahot60", "o sub", "o max", "oa90", "ohot10", "ohot60",
        "o spd", "o worst", "ofrz", "ostl/m", "waits/m", "A spd", "bad"
    );
}

fn print_row(room: &str, l: u32, var: &str, x: &RowOut) {
    println!(
        "{:<4} {:>2} {:<8} | {:>5.1}% {:>3}/{:>2}/{:>2} {:>6.2} {:>6.0} {:>5.0}% | {:>5.2}% {:>5.2}% {:>4} {:>5.1}% {:>5.1}% | {:>7.4} {:>7.4} {:>4} {:>6.1} | {:>7.1} {:>6.4} {:>3}",
        room,
        l,
        var,
        x.a_share * 100.0,
        x.a_age.0,
        x.a_age.1,
        x.a_age.2,
        x.a_press,
        x.a_stall_min,
        x.a_hot60 * 100.0,
        x.o_share * 100.0,
        x.o_share_max * 100.0,
        x.o_age90,
        x.o_hot10 * 100.0,
        x.o_hot60 * 100.0,
        x.o_speed,
        x.o_wmin,
        x.o_freeze,
        x.o_stall_min,
        x.waits_min,
        x.a_speed,
        x.bad
    );
    if MARKS.load(std::sync::atomic::Ordering::Relaxed) {
        let parts: Vec<String> = MARK_T
            .iter()
            .zip(&x.marks)
            .map(|((h, s), m)| format!("{}/{}: A {:.0}% o {:.1}% (max {:.0}%)", h, s, m.0 * 100.0, m.1 * 100.0, m.2 * 100.0))
            .collect();
        println!("{:<16} marks (time at level >= 1) {}", "", parts.join(" | "));
    }
}

static MARKS: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn main() {
    let args = Args::from_env();
    let secs: f64 = args.parse("--secs", 300.0);
    let seeds: u64 = args.parse("--seeds", 3);
    let noisy = args.has("--noisy");
    let alink = args.get("--alink").unwrap_or_else(|| "l26".into());
    let mode = std::env::args().nth(1).unwrap_or_default();
    MARKS.store(args.has("--marks"), std::sync::atomic::Ordering::Relaxed);
    println!(
        "netl_sim {}: {} s x {} seeds; client = L26-FIX O1+O2 (audio pacer, arm gate, layer-C view); steady stations {}; A link {}",
        mode,
        secs,
        seeds,
        if noisy { "noisy" } else { "calm" },
        alink
    );
    println!("columns: A sub = A's substituted share of composed sets; age = A's substitute key age (frames); Apress = A's extra press delay (frames);");
    println!("  Astl/m = A's stall frames/min; Ahot60 = A's windows with >= 60 substitutes; o = the other stations: sub share mean / max,");
    println!("  oa90 = key age p90, ohot10/60 = share of their 10-s windows with >= 10 / >= 60 substitutes (B9 SUBST_HOT / SEVERE),");
    println!("  speed mean, worst 10-s window, longest freeze (frames), stall frames/min; waits/m = deadline passed but set waited");
    match mode.as_str() {
        "table" => {
            let rooms = args.get("--rooms").unwrap_or_else(|| "m2,m3,m4,m8".into());
            let ls = args.get("--ls").unwrap_or_else(|| "5,6".into());
            let vars = args.get("--variants").unwrap_or_else(|| "base,k1,cap8,cap17,skip17".into());
            header();
            for room in rooms.split(',') {
                for l in ls.split(',').filter_map(|x| x.trim().parse::<u32>().ok()) {
                    for v in vars.split(',') {
                        let x = row(room, l, secs, seeds, noisy, &alink, v);
                        print_row(room, l, v, &x);
                    }
                }
            }
        }
        "lscan" => {
            let room = args.get("--room").unwrap_or_else(|| "m4".into());
            let vars = args.get("--variants").unwrap_or_else(|| "base".into());
            header();
            for l in 3..=9u32 {
                for v in vars.split(',') {
                    let x = row(&room, l, secs, seeds, noisy, &alink, v);
                    print_row(&room, l, v, &x);
                }
            }
        }
        _ => {
            eprintln!("modes: table | lscan (see the doc comment)");
            std::process::exit(2)
        }
    }
}
