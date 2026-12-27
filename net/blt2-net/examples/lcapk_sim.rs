//! LCAP-KURAL (3.5, ruling 219): the L the relay picks for a late-fill room
//! with `--l-normal` off (today) and on, per ceiling case, and what each L
//! does to the stations, on NET-L's logged rooms. Simulation only: nothing
//! here is used by the relay or the app.
//!
//! Rooms and links are NET-L's (`examples/netl_sim.rs`, the live event log's
//! numbers, slot letters only): `m2`, `m3`, `m4`, `m8`, A = the spiky (L26)
//! link, the others steady (`--noisy`: their occasional spikes). The client
//! is the merged L26-FIX client (audio pacer, arm gate, layer-C view, lag
//! arming), the relay the B15 deadline relay.
//!
//! The L: every station's whole-session RTT (p50, p99.5) is sampled from its
//! own link model over `--hist` seconds (an independent seed: the lobby and
//! the earlier games), then today's session rule (`relay::session_l` over
//! every member, clamped to the ceiling; a later game, so no first-game
//! step) and the new rule (`relay::lnormal::decide`) choose. The M5 replay
//! term of today's rule is not modelled (the live log: every DS_OPEN was at
//! the ceiling anyway).
//!
//! ```text
//! cargo run --offline --release --example lcapk_sim -- [--rooms m2,m3,m4,m8] [--ceilings 5,9,3] [--noisy] [--secs 300] [--seeds 3]
//! ```

use blt2_net::relay::lnormal::{decide, LkMember};
use blt2_net::relay::{session_l, SessMember};
use blt2_net::replaysim::deadline::{run_deadline, DeadlineCfg, DeadlineResult, SpikeProfile, SpikyLink};
use blt2_net::replaysim::{frame_ms, DelayModel, Pacing, ReplayCfg};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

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

fn steady_noise() -> SpikeProfile {
    SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.05, 0.3), gap_s: 40.0, extra_ms: (40.0, 120.0) }
}

struct Room {
    ups: Vec<Box<dyn DelayModel>>,
    downs: Vec<Box<dyn DelayModel>>,
    a: usize,
}

/// NET-L's `build` with `--alink l26`.
fn build(room: &str, seed: u64, secs: f64, noisy: bool) -> Room {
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
    let sched = a_clusters().schedule(&mut rng, horizon);
    ups.push(Box::new(SpikyLink::new(&mut rng, 16.0, 12.0, sched.clone(), 0.5)));
    downs.push(Box::new(SpikyLink::new(&mut rng, 16.0, 12.0, sched, 0.5)));
    let a = ups.len() - 1;
    Room { ups, downs, a }
}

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

fn q(v: &mut [f64], p: f64) -> f64 {
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() as f64 * p).ceil() as usize).clamp(1, v.len()) - 1]
}

/// Whole-session p50 / p99.5 RTT per station (the relay's session history:
/// one sample per 1/30 s, i.e. time-weighted), `hist` s of an independent seed.
fn session_stats(room: &str, seed: u64, hist: f64, noisy: bool) -> Vec<(f64, f64)> {
    let mut r = build(room, seed, hist, noisy);
    let n = r.ups.len();
    let mut out = Vec::new();
    for i in 0..n {
        let mut v = Vec::new();
        let mut t = 0.0;
        while t < hist * 1000.0 {
            v.push(r.ups[i].sample_delay(t) + r.downs[i].sample_delay(t));
            t += 1000.0 / 30.0;
        }
        out.push((q(&mut v.clone(), 0.5), q(&mut v, 0.995)));
    }
    out
}

/// (today's L, the new L, the slow stations' letters) for one ceiling.
fn choose(stats: &[(f64, f64)], ceiling: u32, hist: f64) -> (u32, u32, String) {
    let sm: Vec<SessMember> = stats
        .iter()
        .enumerate()
        .map(|(i, &(p50, q))| SessMember { slot: i as u8, p50_ms: p50, q_ms: q, total_s: hist, match_s: hist * 0.6 })
        .collect();
    let today = session_l(&sm, 2, ceiling).map(|x| x.0).unwrap_or(ceiling);
    if ceiling > 5 {
        return (today, today, "-".into());
    }
    let lk: Vec<LkMember> = sm
        .iter()
        .map(|m| LkMember { slot: m.slot, p50_ms: m.p50_ms, q_raw_ms: m.q_ms, q_ms: m.q_ms, total_s: m.total_s, match_s: m.match_s })
        .collect();
    let d = decide(&lk, 0, today, 2, ceiling, false, 1);
    let letters = "BCDEFGHA";
    let n = stats.len();
    // the steady stations are B, C, ... in slot order, the spiky one A (last)
    let slow: String = (0..n)
        .filter(|i| d.slow >> i & 1 != 0)
        .map(|i| if i == n - 1 { 'A' } else { letters.as_bytes()[i] as char })
        .collect();
    (today, d.l, if slow.is_empty() { "-".into() } else { slow })
}

struct Out {
    a_sub: f64,
    a_press: f64,
    a_stall: f64,
    o_sub: f64,
    o_sub_max: f64,
    o_stall: f64,
    speed: f64,
    worst: f64,
    bad: u64,
}

fn run(room: &str, l: u32, secs: f64, seeds: u64, noisy: bool) -> Out {
    let mut o = Out { a_sub: 0.0, a_press: 0.0, a_stall: 0.0, o_sub: 0.0, o_sub_max: 0.0, o_stall: 0.0, speed: 0.0, worst: f64::INFINITY, bad: 0 };
    let mins = secs / 60.0 * seeds as f64;
    let mut on = 0.0;
    let mut rs: Vec<(DeadlineResult, usize)> = Vec::new();
    for seed in 1..=seeds {
        let mut r = build(room, seed, secs, noisy);
        let n = r.ups.len();
        let mut dc = fixed_client(n);
        dc.key_seed = seed;
        let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
        rs.push((run_deadline(&cfg, &dc, &mut r.ups, &mut r.downs), r.a));
    }
    for (r, a) in &rs {
        let sets = r.sets_composed.max(1) as f64;
        let x = &r.stations[*a];
        o.a_sub += x.substituted as f64 / sets / seeds as f64;
        o.a_press += x.a_delay_mean / seeds as f64;
        o.a_stall += x.stall_frames as f64 / mins;
        o.bad += r.seq_asserts + r.seq_errors + r.subst_seed_bad + r.all_substitute_sets;
        for (i, g) in r.stations.iter().enumerate() {
            o.speed += g.speed;
            o.worst = o.worst.min(g.win_min);
            if i == *a {
                continue;
            }
            let sh = g.substituted as f64 / sets;
            o.o_sub += sh;
            o.o_sub_max = o.o_sub_max.max(sh);
            o.o_stall += g.stall_frames as f64 / mins;
            on += 1.0;
        }
    }
    o.speed /= (on + seeds as f64).max(1.0);
    o.o_sub /= on.max(1.0);
    o.o_stall /= on.max(1.0);
    o
}

fn main() {
    let args = Args::from_env();
    let secs: f64 = args.parse("--secs", 300.0);
    let seeds: u64 = args.parse("--seeds", 3);
    let hist: f64 = args.parse("--hist", 600.0);
    let noisy = args.has("--noisy");
    let rooms = args.get("--rooms").unwrap_or_else(|| "m2,m3,m4,m8".into());
    let ceilings = args.get("--ceilings").unwrap_or_else(|| "5,9,3".into());
    let f = frame_ms();
    println!(
        "lcapk_sim: {} s x {} seeds, session history {} s, steady stations {}; client L26-FIX, relay B15 deadline",
        secs,
        seeds,
        hist,
        if noisy { "noisy" } else { "calm" }
    );
    println!("felt delay = L x {:.1} ms (+ A's extra press delay); stall = stall frames per minute; speed = mean over stations, worst 10-s window", f);
    println!(
        "{:<4} {:>4} {:>4} | {:<5} {:>2} | {:>6} {:>7} {:>7} | {:>6} {:>6} {:>7} {:>6} | {:>6} {:>6} {:>3}",
        "room", "ceil", "flag", "slow", "L", "A sub", "A felt", "A stl/m", "o sub", "o max", "o felt", "o stl/m", "speed", "worst", "bad"
    );
    for room in rooms.split(',') {
        let stats = session_stats(room, 1000, hist, noisy);
        let st: Vec<String> = stats.iter().map(|(p, q)| format!("{:.0}/{:.0}", p, q)).collect();
        println!("{} session RTT p50/p99.5 (B, C, ..., A last): {}", room, st.join(" "));
        for c in ceilings.split(',').filter_map(|x| x.trim().parse::<u32>().ok()) {
            let (today, new, slow) = choose(&stats, c, hist);
            for (flag, l) in [("off", today), ("on", new)] {
                if flag == "on" && new == today {
                    println!("{:<4} {:>4} {:>4} | {:<5} {:>2} | (same L as off)", room, (c * 50 + 1) / 3, flag, slow, l);
                    continue;
                }
                let x = run(room, l, secs, seeds, noisy);
                println!(
                    "{:<4} {:>4} {:>4} | {:<5} {:>2} | {:>5.1}% {:>5.0}ms {:>7.1} | {:>5.2}% {:>5.2}% {:>5.0}ms {:>6.1} | {:>6.4} {:>6.4} {:>3}",
                    room,
                    (c * 50 + 1) / 3,
                    flag,
                    if flag == "on" { slow.as_str() } else { "" },
                    l,
                    x.a_sub * 100.0,
                    l as f64 * f + x.a_press * f,
                    x.a_stall,
                    x.o_sub * 100.0,
                    x.o_sub_max * 100.0,
                    l as f64 * f,
                    x.o_stall,
                    x.speed,
                    x.worst,
                    x.bad
                );
            }
        }
    }
}
