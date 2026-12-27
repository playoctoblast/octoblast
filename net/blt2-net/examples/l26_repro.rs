//! L26-INCELEME (3.5): the 26 Nov 2026 live evening through
//! `replaysim::deadline::run_deadline` (the real `Sequencer`, B15's model).
//! Investigation only: nothing here is used by the relay or the app.
//!
//! The rooms are built from the live event log's numbers (`rtt` and
//! `tick_member` records; the players are slot letters, no names):
//! - `m2`: two stations, the host (RTT p50 21 / p95 23 ms) and player A.
//! - `m4`: five stations, four steady ones (p50 22, 41, 20, 39 ms) and A.
//!
//! Player A's link: `base` ms RTT split half each way, exponential jitter of
//! mean `jit` ms on each direction, and (unless `--no-spikes`) short delay
//! clusters of +100..+200 ms (0.1-0.4 s, about every 20 s) for the tail
//! (live max >= 256 ms). `calib` prints the RTT quantiles of a profile next
//! to the live ones; `sweep` gives A's substituted share as a function of his
//! RTT offset and jitter; `detail` prints the key age, lateness and catch-up
//! numbers of one profile.
//!
//! Client model: `--real-client` (default in `detail` and the second sweep)
//! is B15's catch-up as built in app20 `session/net_late.h`, with layer C's
//! view: a substitute arms the rule only when its keys differ from what the
//! station sent (B15 F2). `--b15-model` counts every substitute (the stage-1
//! simulation). `--ppm P`: A's frame timer is P ppm slow (negative: fast).
//!
//! ```text
//! cargo run --offline --release --example l26_repro -- calib
//! cargo run --offline --release --example l26_repro -- sweep [--room m2] [--l 5] [--secs 300] [--seeds 3] [--ppm 0]
//! cargo run --offline --release --example l26_repro -- detail [--room m2] [--l 5] [--base 30] [--jit 13] [--b15-model] [--ppm 0]
//! cargo run --offline --release --example l26_repro -- lsweep [--room m2]
//! ```

use blt2_net::replaysim::deadline::{
    rtt_quantiles, run_deadline, CushionMode, CushionParams, DeadlineCfg, DeadlineResult, SpikeProfile, SpikyLink,
};
use blt2_net::replaysim::{frame_ms, DelayModel, Pacing, ReplayCfg};
use blt2_net::rng::Rng;
use blt2_net::util::Args;
use std::sync::atomic::{AtomicBool, Ordering};

/// The steady stations' RTT p50 (ms) and one-way jitter (exp mean) per room.
fn steady(room: &str) -> Vec<(f64, f64)> {
    match room {
        "m4" => vec![(21.0, 0.5), (40.0, 0.7), (19.5, 0.5), (38.0, 1.2)],
        "m3" => vec![(20.0, 0.5), (19.5, 0.5), (39.5, 0.7)],
        // L26-FIX: an 8-player room (7 steady stations and A)
        "m8" => vec![(21.0, 0.5), (40.0, 0.7), (19.5, 0.5), (38.0, 1.2), (25.0, 0.6), (30.0, 0.8), (22.0, 0.5)],
        _ => vec![(20.5, 0.5)],
    }
}

fn a_spikes() -> SpikeProfile {
    SpikeProfile {
        period_s: 1.0,
        window_s: 1.0,
        phase_s: 0.0,
        cluster_s: (0.1, 0.4),
        gap_s: 20.0,
        extra_ms: (100.0, 200.0),
    }
}

struct Room {
    ups: Vec<Box<dyn DelayModel>>,
    downs: Vec<Box<dyn DelayModel>>,
    a: usize,
}

fn build(room: &str, seed: u64, secs: f64, base: f64, jit: f64, spikes: bool) -> Room {
    let mut rng = Rng::derive(seed, 0x126);
    let horizon = secs * 1000.0 + 5000.0;
    let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
    let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
    for (rtt, j) in steady(room) {
        let b = (rtt - 2.0 * j).max(1.0) / 2.0;
        ups.push(Box::new(SpikyLink::new(&mut rng, b, j, Vec::new(), 0.5)));
        downs.push(Box::new(SpikyLink::new(&mut rng, b, j, Vec::new(), 0.5)));
    }
    let sched = if spikes { a_spikes().schedule(&mut rng, horizon) } else { Vec::new() };
    ups.push(Box::new(SpikyLink::new(&mut rng, base / 2.0, jit, sched.clone(), 0.5)));
    downs.push(Box::new(SpikyLink::new(&mut rng, base / 2.0, jit, sched, 0.5)));
    let a = ups.len() - 1;
    Room { ups, downs, a }
}

/// `--audio`: every station paced like app20's audio-led `net_pace_frame`
/// (deadline::audio_pacer) instead of an ideal timer.
static AUDIO: AtomicBool = AtomicBool::new(false);
/// `--early-drop`: the app-side "catch-up without audio surplus" option.
static EARLY_DROP: AtomicBool = AtomicBool::new(false);
/// `--max-stale N`: the relay's existing `--late-stale N` (default 30).
static MAX_STALE: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(30);
/// L26-FIX: `--arm-gate` models the client's session arming (net_late.h armed()).
static ARM_GATE: AtomicBool = AtomicBool::new(false);
/// L26-FIX: `--lag-arm` option O2 (arm on > L queued; catch up while lag_q queued).
static LAG_ARM: AtomicBool = AtomicBool::new(false);
/// L26-FIX: `--no-starve-lag` (layer C's starve nudge not applied while the lag rule runs).
static NO_STARVE: AtomicBool = AtomicBool::new(false);
/// L26-FIX: `--compress R` option O1 (time compression, at most R of a frame's samples per frame; f64 bits).
static COMPRESS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
/// L26-FIX: `--idle`: A presses nothing (every substitute is byte-identical: B15 F2).
static IDLE: AtomicBool = AtomicBool::new(false);
/// L26-FIX: `--lag-margin M` extra sets the lag rule leaves queued (design: 0).
static LAG_MARGIN: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(0);
/// L26-FIX: `--no-spikes` for fixtable.
static SPIKES: AtomicBool = AtomicBool::new(true);
/// L26-FIX: `--min-q Q` the catch-up runs only while Q sets are queued (as built: 1).
static MIN_Q: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
/// L26-FIX: `--factor F` the catch-up factor (2 on Mac / PC, 1.25 on the Switch; f64 bits).
static FACTOR: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0x4000_0000_0000_0000);
/// L26-YASTIK-SES: the cushion (`cushtable` sets it per row) and the skip planner.
static CUSHION: std::sync::Mutex<CushionMode> = std::sync::Mutex::new(CushionMode::Off);
static SKIP: AtomicBool = AtomicBool::new(false);
/// L26-YASTIK-SES: a burst that leaves A 10 sets behind at this time (ms; 0 = none)
static PAUSE_MS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

fn dcfg(n: usize, a: usize, real_client: bool, ppm: f64) -> DeadlineCfg {
    let mut p = vec![0.0; n];
    p[a] = ppm;
    let audio = vec![AUDIO.load(Ordering::Relaxed); n];
    let early_audio_drop = EARLY_DROP.load(Ordering::Relaxed);
    let max_stale = MAX_STALE.load(Ordering::Relaxed);
    let mut keys = Vec::new();
    if IDLE.load(Ordering::Relaxed) {
        keys = vec![Vec::new(); n];
        keys[a] = vec![0u16];
    }
    DeadlineCfg {
        visible_only: real_client,
        clock_ppm: p,
        audio,
        early_audio_drop,
        max_stale,
        keys,
        arm_gate: ARM_GATE.load(Ordering::Relaxed),
        lag_arm: LAG_ARM.load(Ordering::Relaxed),
        lag_no_starve: NO_STARVE.load(Ordering::Relaxed),
        lag_margin: LAG_MARGIN.load(Ordering::Relaxed),
        catchup_min_q: MIN_Q.load(Ordering::Relaxed),
        catchup: f64::from_bits(FACTOR.load(Ordering::Relaxed)),
        audio_compress: f64::from_bits(COMPRESS.load(Ordering::Relaxed)),
        cushion: *CUSHION.lock().unwrap(),
        audio_skip: SKIP.load(Ordering::Relaxed),
        pause: match PAUSE_MS.load(Ordering::Relaxed) {
            0 => None,
            ms => Some((a, ms as f64, 10)),
        },
        ..DeadlineCfg::recommended(Vec::new())
    }
}

fn one(room: &str, l: u32, secs: f64, seed: u64, base: f64, jit: f64, spikes: bool, real_client: bool, ppm: f64) -> (DeadlineResult, usize) {
    let mut r = build(room, seed, secs, base, jit, spikes);
    let n = r.ups.len();
    let mut dc = dcfg(n, r.a, real_client, ppm);
    dc.key_seed = seed;
    let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
    (run_deadline(&cfg, &dc, &mut r.ups, &mut r.downs), r.a)
}

fn q(v: &mut Vec<f64>, p: f64) -> f64 {
    if v.is_empty() {
        return f64::NAN;
    }
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    v[((v.len() - 1) as f64 * p).round() as usize]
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

/// The live quantiles of player A (rtt records of the four games).
const LIVE: [(&str, f64, f64, f64); 4] =
    [("game 1", 50.0, 94.0, 145.0), ("game 2", 53.0, 91.0, 124.0), ("game 3", 48.0, 78.0, 138.0), ("game 4", 56.0, 88.0, 131.0)];

fn calib(secs: f64) {
    println!("Live player A RTT (relay rtt records): p50 / p95 / p99 ms");
    for (g, a, b, c) in LIVE {
        println!("  {:<7} {:5.0} {:5.0} {:5.0}", g, a, b, c);
    }
    println!("Model (time-sampled like the relay), seed 1:");
    for (base, jit) in [(30.0, 13.0), (32.0, 12.0), (34.0, 11.0), (28.0, 14.0), (36.0, 10.0)] {
        for spikes in [true, false] {
            let mut r = build("m2", 1, secs, base, jit, spikes);
            let (mut u, mut d) = (r.ups.remove(r.a), r.downs.remove(r.a));
            let (p50, p95, p99) = rtt_quantiles(u.as_mut(), d.as_mut(), secs);
            println!("  base {:4.0} jit {:4.1} spikes {:<5}: p50 {:5.1} p95 {:5.1} p99 {:5.1}", base, jit, spikes, p50, p95, p99);
        }
    }
    let mut r = build("m4", 1, secs, 30.0, 13.0, true);
    for s in 0..r.a {
        let (mut u, mut d) = (r.ups.remove(0), r.downs.remove(0));
        let (p50, p95, p99) = rtt_quantiles(u.as_mut(), d.as_mut(), secs);
        println!("  m4 steady station {}: p50 {:5.1} p95 {:5.1} p99 {:5.1}", s, p50, p95, p99);
    }
}

struct Sum {
    share: f64,
    good_speed: f64,
    good_wmin: f64,
    a_speed: f64,
    waits: u64,
    bad: u64,
}

fn summarize(rs: &[(DeadlineResult, usize)]) -> Sum {
    let mut s = Sum { share: 0.0, good_speed: 0.0, good_wmin: f64::INFINITY, a_speed: 0.0, waits: 0, bad: 0 };
    let mut ng: f64 = 0.0;
    for (r, a) in rs {
        let x = &r.stations[*a];
        let sets = r.sets_composed.max(1) as f64;
        s.share += x.substituted as f64 / sets;
        s.a_speed += x.speed;
        s.waits += r.cap_waits;
        s.bad += r.seq_asserts + r.seq_errors + r.subst_seed_bad + r.all_substitute_sets;
        for (i, g) in r.stations.iter().enumerate() {
            if i != *a {
                ng += 1.0;
                s.good_speed += g.speed;
                s.good_wmin = s.good_wmin.min(g.win_min);
            }
        }
    }
    let k = rs.len() as f64;
    s.share /= k;
    s.a_speed /= k;
    s.good_speed /= ng.max(1.0);
    s
}

fn sweep(room: &str, l: u32, secs: f64, seeds: u64, ppm: f64, spikes: bool) {
    let lf = l as f64 * frame_ms();
    for real in [false, true] {
        println!(
            "\nroom {} L={} ({:.0} ms), A clock {} ppm, client model: {}; cell = A's substituted share of the sets (mean of {} seeds)",
            room,
            l,
            lf,
            ppm,
            if real { "as built (layer C own_lag_bad: only key-differing substitutes arm the catch-up)" } else { "B15 stage-1 (every substitute arms it)" },
            seeds
        );
        let jits = [0.5, 3.0, 6.0, 9.0, 12.0, 15.0];
        print!("{:>18}", "A base RTT \\ jit");
        for j in jits {
            print!(" {:>7}", format!("{}ms", j));
        }
        println!();
        for base in [20.0, 25.0, 30.0, 35.0, 40.0, 45.0, 50.0, 55.0, 60.0] {
            print!("{:>18}", format!("{} ms", base));
            for j in jits {
                let rs: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, j, spikes, real, ppm)).collect();
                let s = summarize(&rs);
                print!(" {:>7}", format!("{:.0}%{}", s.share * 100.0, if s.bad > 0 { "!" } else { "" }));
            }
            println!();
        }
    }
}

fn detail(room: &str, l: u32, secs: f64, seeds: u64, base: f64, jit: f64, spikes: bool, real: bool, ppm: f64) {
    let f = frame_ms();
    println!(
        "room {} L={} A base {} jit {} spikes {} client {} ppm {} ({} s x {} seeds)",
        room,
        l,
        base,
        jit,
        spikes,
        if real { "as-built" } else { "b15-model" },
        ppm,
        secs,
        seeds
    );
    let rs: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, jit, spikes, real, ppm)).collect();
    let s = summarize(&rs);
    println!(
        "  A substituted {:.1} % of the sets; steady stations speed {:.4} (worst 10-s window {:.4}); A speed {:.4}; waits {}; invariant failures {}",
        s.share * 100.0,
        s.good_speed,
        s.good_wmin,
        s.a_speed,
        s.waits,
        s.bad
    );
    let mut hist = vec![0u64; 41];
    let (mut adrop, mut aruns, mut aunder, mut aqmax, mut nudge) = (0u64, 0u64, 0u64, 0.0f64, 0.0f64);
    let (mut late, mut sec, mut early, mut ep, mut run_max, mut vis, mut sub, mut freeze, mut stalls) =
        (Vec::new(), Vec::new(), 0u64, 0u64, 0u64, 0u64, 0u64, 0u64, 0u64);
    for (r, a) in &rs {
        let x = &r.stations[*a];
        for (i, c) in x.sub_age_hist.iter().enumerate() {
            hist[i] += c;
        }
        late.extend(x.late_ms.iter().copied());
        // per-second speed ratio, the first 5 s left out (DS open)
        sec.extend(x.sec_ticks.iter().skip(5).map(|&t| t as f64 / (1000.0 / f)));
        early += x.early_frames;
        ep += x.early_episodes;
        run_max = run_max.max(x.early_run_max);
        vis += x.subst_visible;
        sub += x.substituted;
        freeze = freeze.max(x.longest_freeze);
        stalls += x.stall_frames;
        adrop += x.audio_dropped_frames;
        aruns += x.audio_drop_runs;
        aunder += x.audio_underruns;
        aqmax = aqmax.max(x.audio_q_max);
        nudge += x.nudge_mean / rs.len() as f64;
    }
    let mins = secs / 60.0 * seeds as f64;
    let tot: u64 = hist.iter().sum();
    println!(
        "  key age of A's substitutes (inputs = frames): p50 {} p90 {} p99 {} max {}; added input delay p50 {:.0} ms p90 {:.0} ms",
        hist_q(&hist, 0.5),
        hist_q(&hist, 0.9),
        hist_q(&hist, 0.99),
        hist.iter().rposition(|&c| c > 0).unwrap_or(0),
        hist_q(&hist, 0.5) as f64 * f,
        hist_q(&hist, 0.9) as f64 * f
    );
    print!("  age histogram (share):");
    for (i, &c) in hist.iter().enumerate().take(12) {
        if c > 0 {
            print!(" {}:{:.1}%", i, c as f64 * 100.0 / tot.max(1) as f64);
        }
    }
    println!();
    println!(
        "  A's real input after its set closed: p10 {:.1} p50 {:.1} p90 {:.1} p99 {:.1} ms",
        q(&mut late.clone(), 0.1),
        q(&mut late.clone(), 0.5),
        q(&mut late.clone(), 0.9),
        q(&mut late, 0.99)
    );
    println!(
        "  substitutes A's client can see (keys differ): {:.1} % of them ({:.0}/min); catch-up early frames {:.0}/min in {:.1} episodes/min, longest {} frames",
        vis as f64 * 100.0 / sub.max(1) as f64,
        vis as f64 / mins,
        early as f64 / mins,
        ep as f64 / mins,
        run_max
    );
    println!(
        "  A per-second speed ratio: min {:.3} p1 {:.3} p5 {:.3} p50 {:.3} p95 {:.3} max {:.3}; stall frames {:.0}/min, longest freeze {} frames",
        q(&mut sec.clone(), 0.0),
        q(&mut sec.clone(), 0.01),
        q(&mut sec.clone(), 0.05),
        q(&mut sec.clone(), 0.5),
        q(&mut sec.clone(), 0.95),
        q(&mut sec, 1.0),
        stalls as f64 / mins,
        freeze
    );
    if AUDIO.load(Ordering::Relaxed) {
        println!(
            "  A audio (pacer model): dropped frames {:.1}/min in {:.2} skips/min, underruns {:.2}/min, deepest queue {:.0} samples ({:.0} ms), mean timer trim {:+.3} %",
            adrop as f64 / mins,
            aruns as f64 / mins,
            aunder as f64 / mins,
            aqmax,
            aqmax / 32.7285,
            nudge * 100.0
        );
    }
}

fn lsweep(room: &str, secs: f64, seeds: u64, base: f64, jit: f64, ppm: f64) {
    println!("room {} A base {} jit {} ppm {}: A's substituted share by L (as-built client / B15 model)", room, base, jit, ppm);
    for l in 4..=9u32 {
        let a: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, jit, true, true, ppm)).collect();
        let b: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, jit, true, false, ppm)).collect();
        let (sa, sb) = (summarize(&a), summarize(&b));
        println!(
            "  L={} ({:3.0} ms): {:5.1} % / {:5.1} %   steady speed {:.4} / {:.4}",
            l,
            l as f64 * frame_ms(),
            sa.share * 100.0,
            sb.share * 100.0,
            sa.good_speed,
            sb.good_speed
        );
    }
}

/// L26-FIX: one row of the before / after table (A-like link, the audio pacer
/// on every station, layer C's view of substitutes, the client's arm gate).
struct FixRow {
    share: f64,
    age: (usize, usize, usize, usize),
    good_speed: f64,
    good_wmin: f64,
    relay_max: f64,
    a_speed: f64,
    aq: (f64, f64, f64),
    drops_min: f64,
    skips_min: f64,
    under_min: f64,
    early_min: f64,
    comp_ms_min: f64,
    stall_min: f64,
    freeze: u64,
    sec_p1: f64,
    press_delay: f64,
    others_early: u64,
    others_sub: f64,
    others_age: (usize, usize),
    armed: u64,
    bad: u64,
}

fn fixrow(room: &str, l: u32, secs: f64, seeds: u64, base: f64, jit: f64) -> FixRow {
    let spikes = SPIKES.load(Ordering::Relaxed);
    let rs: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, jit, spikes, true, 0.0)).collect();
    let s = summarize(&rs);
    let mut hist = vec![0u64; 41];
    let mut qh = vec![0u64; 129];
    let (mut drops, mut skips, mut under, mut early, mut comp, mut qmax, mut armed, mut relay_max) = (0u64, 0u64, 0u64, 0u64, 0.0f64, 0.0f64, 0u64, 0.0f64);
    let (mut stalls, mut freeze, mut sec, mut pd, mut oe) = (0u64, 0u64, Vec::new(), 0.0f64, 0u64);
    let (mut osub, mut on) = (0.0f64, 0.0f64);
    let mut oh = vec![0u64; 41];
    for (r, a) in &rs {
        let x = &r.stations[*a];
        for (i, c) in x.sub_age_hist.iter().enumerate() {
            hist[i] += c;
        }
        for (i, c) in x.audio_q_hist.iter().enumerate() {
            qh[i] += c;
        }
        drops += x.audio_dropped_frames;
        skips += x.audio_drop_runs;
        under += x.audio_underruns;
        early += x.early_frames;
        comp += x.audio_compressed;
        qmax = qmax.max(x.audio_q_max);
        armed += x.armed_at.is_some() as u64;
        relay_max = relay_max.max(r.relay_speed);
        stalls += x.stall_frames;
        pd += x.a_delay_mean / seeds as f64;
        oe += r.stations.iter().enumerate().filter(|(i, _)| i != a).map(|(_, g)| g.early_frames).sum::<u64>();
        for (i, g) in r.stations.iter().enumerate() {
            if i != *a {
                osub += g.substituted as f64 / r.sets_composed.max(1) as f64;
                for (j, c) in g.sub_age_hist.iter().enumerate() {
                    oh[j] += c;
                }
                on += 1.0;
            }
        }
        freeze = freeze.max(x.longest_freeze);
        sec.extend(x.sec_ticks.iter().skip(5).map(|&t| t as f64 / (1000.0 / frame_ms())));
    }
    let mins = secs / 60.0 * seeds as f64;
    FixRow {
        share: s.share,
        age: (hist_q(&hist, 0.5), hist_q(&hist, 0.9), hist_q(&hist, 0.99), hist.iter().rposition(|&c| c > 0).unwrap_or(0)),
        good_speed: s.good_speed,
        good_wmin: s.good_wmin,
        relay_max,
        a_speed: s.a_speed,
        aq: (hist_q(&qh, 0.5) as f64 * 64.0, hist_q(&qh, 0.9) as f64 * 64.0, qmax),
        drops_min: drops as f64 / mins,
        skips_min: skips as f64 / mins,
        under_min: under as f64 / mins,
        early_min: early as f64 / mins,
        comp_ms_min: comp / 32.7285 / mins,
        stall_min: stalls as f64 / mins,
        freeze,
        sec_p1: q(&mut sec, 0.01),
        press_delay: pd,
        others_early: oe,
        others_sub: osub / on.max(1.0),
        others_age: (hist_q(&oh, 0.9), oh.iter().rposition(|&c| c > 0).unwrap_or(0)),
        armed,
        bad: s.bad,
    }
}

/// `fixtable [--rooms m2,m3,m4,m8] [--ls 5,6] [--compress R] [--idle]`: as built against O1 and O1 + O2.
fn fixtable(args: &Args, secs: f64, seeds: u64, base: f64, jit: f64) {
    let rooms = args.get("--rooms").unwrap_or_else(|| "m2,m3,m4,m8".into());
    let ls = args.get("--ls").unwrap_or_else(|| "5,6".into());
    let r = args.parse("--compress", 0.25f64);
    let r = if r > 0.0 { r } else { 0.25 };
    let idle = args.has("--idle");
    IDLE.store(idle, Ordering::Relaxed);
    AUDIO.store(true, Ordering::Relaxed);
    ARM_GATE.store(true, Ordering::Relaxed);
    EARLY_DROP.store(false, Ordering::Relaxed);
    println!(
        "fixtable: A base {} jit {} {}; {} s x {} seeds; A {}; audio pacer on every station; arm gate on; O1 compress {}; lag margin {}",
        base,
        jit,
        if SPIKES.load(Ordering::Relaxed) { "with clusters" } else { "no clusters" },
        secs,
        seeds,
        if idle { "idle (presses nothing)" } else { "synthetic keys" },
        r,
        LAG_MARGIN.load(Ordering::Relaxed)
    );
    println!(
        "{:<4} {:>2} {:<9} | {:>6} | {:>14} | {:>7} {:>7} {:>7} {:>6} | {:>17} {:>6} {:>6} {:>5} | {:>6} {:>7} {:>7} {:>3} {:>5} {:>6} {:>6} {:>6} {:>5} | {:>5} {:>3}",
        "room", "L", "variant", "subst", "age 50/90/99/mx", "others", "worst10", "relaymx", "A spd", "A aq 50/90/max", "drop/m", "skip/m", "und/m", "early/m", "compms/m", "stall/m", "frz", "secp1", "Apress", "oearly", "osub%", "oage", "armed", "bad"
    );
    for room in rooms.split(',') {
        for l in ls.split(',').filter_map(|x| x.trim().parse::<u32>().ok()) {
            for (name, comp, lag) in [("as-built", 0.0, false), ("O1", r, false), ("O1+O2", r, true)] {
                COMPRESS.store(f64::to_bits(comp), Ordering::Relaxed);
                LAG_ARM.store(lag, Ordering::Relaxed);
                NO_STARVE.store(lag, Ordering::Relaxed);
                let x = fixrow(room, l, secs, seeds, base, jit);
                println!(
                    "{:<4} {:>2} {:<9} | {:>5.1}% | {:>3}/{:>3}/{:>3}/{:>3} | {:>7.4} {:>7.4} {:>7.4} {:>6.4} | {:>5.0}/{:>5.0}/{:>5.0} {:>6.1} {:>6.2} {:>5.2} | {:>6.0} {:>7.0} {:>7.0} {:>3} {:>5.3} {:>6.2} {:>6} {:>6.3} {:>2}/{:>2} | {:>3}/{} {:>3}",
                    room, l, name, x.share * 100.0, x.age.0, x.age.1, x.age.2, x.age.3, x.good_speed, x.good_wmin, x.relay_max, x.a_speed,
                    x.aq.0, x.aq.1, x.aq.2, x.drops_min, x.skips_min, x.under_min, x.early_min, x.comp_ms_min, x.stall_min, x.freeze, x.sec_p1, x.press_delay, x.others_early, x.others_sub * 100.0, x.others_age.0, x.others_age.1, x.armed, seeds, x.bad
                );
            }
        }
    }
}

/// L26-YASTIK-SES: one row of the cushion / skip table (A's link given by
/// base / jit / spikes; the room's steady stations as in `steady`).
struct CushRow {
    share: f64,
    stall_min: f64,
    press_delay: f64,
    age50: usize,
    others_speed: f64,
    others_wmin: f64,
    others_sub: f64,
    cuts_min: f64,
    forced_share: f64,
    cut_ms_min: f64,
    comp_blocks_min: f64,
    comp_ms_min: f64,
    drops_min: f64,
    under_min: f64,
    cush: [f64; 5],
    changes_min: f64,
    catchup_ms: Vec<f64>,
    jit: Vec<u64>,
    bad: u64,
}

fn cushrow(room: &str, l: u32, secs: f64, seeds: u64, base: f64, jit: f64, spikes: bool) -> CushRow {
    let rs: Vec<_> = (1..=seeds).map(|sd| one(room, l, secs, sd, base, jit, spikes, true, 0.0)).collect();
    let s = summarize(&rs);
    let mins = secs / 60.0 * seeds as f64;
    let mut hist = vec![0u64; 41];
    let mut r = CushRow {
        share: s.share,
        stall_min: 0.0,
        press_delay: 0.0,
        age50: 0,
        others_speed: s.good_speed,
        others_wmin: s.good_wmin,
        others_sub: 0.0,
        cuts_min: 0.0,
        forced_share: 0.0,
        cut_ms_min: 0.0,
        comp_blocks_min: 0.0,
        comp_ms_min: 0.0,
        drops_min: 0.0,
        under_min: 0.0,
        cush: [0.0; 5],
        changes_min: 0.0,
        catchup_ms: Vec::new(),
        jit: vec![0; 31],
        bad: s.bad,
    };
    let (mut cuts, mut forced, mut on) = (0u64, 0u64, 0.0f64);
    for (x, a) in &rs {
        let y = &x.stations[*a];
        for (i, c) in y.sub_age_hist.iter().enumerate() {
            hist[i] += c;
        }
        r.stall_min += y.stall_frames as f64 / mins;
        r.press_delay += y.a_delay_mean / seeds as f64;
        cuts += y.skip_cuts;
        forced += y.skip_forced;
        r.cut_ms_min += y.skip_frames / 32.7285 / mins;
        r.comp_blocks_min += y.compress_blocks as f64 / mins;
        r.comp_ms_min += y.audio_compressed / 32.7285 / mins;
        r.drops_min += y.audio_dropped_frames as f64 * 547.0 / mins;
        r.under_min += y.audio_underruns as f64 / mins;
        for k in 0..5 {
            r.cush[k] += y.cushion_share[k] / seeds as f64;
        }
        r.changes_min += y.cushion_changes as f64 / mins;
        for (i, c) in y.jit_hist.iter().enumerate() {
            r.jit[i] += c;
        }
        if let Some(c) = y.catchup_ms {
            r.catchup_ms.push(c);
        }
        for (i, g) in x.stations.iter().enumerate() {
            if i != *a {
                r.others_sub += g.substituted as f64 / x.sets_composed.max(1) as f64;
                on += 1.0;
            }
        }
    }
    r.others_sub /= on.max(1.0);
    r.cuts_min = cuts as f64 / mins;
    r.forced_share = if cuts > 0 { forced as f64 / cuts as f64 } else { 0.0 };
    r.age50 = hist_q(&hist, 0.5);
    r
}

/// `cushtable [--rooms m2,m3,m4,m8] [--links calm,noisy,l26,harsh] [--variants f0,f1,f2,ad] [--t1 MS --t2 MS --hyst H --release S]`
/// KUCUK-3: the variants `a0`, `a1`, `a2`, `a4` are the adaptive cushion with that maximum (Gelişmiş "Yetişme payı" 0 / 1 / 2 / 4).
/// L26-YASTIK-SES: the cushion (fixed 0 / +1 / +2 against adaptive) with the skip planner, O1 + O2 as L26-FIX, the
/// audio pacer on every station, a 10-set burst on A at 150 s (catch-up time).
fn cushtable(args: &Args, secs: f64, seeds: u64) {
    let rooms = args.get("--rooms").unwrap_or_else(|| "m2,m3,m4,m8".into());
    let links = args.get("--links").unwrap_or_else(|| "calm,noisy,l26,harsh".into());
    let variants = args.get("--variants").unwrap_or_else(|| "o1,f0,f1,f2,ad".into());
    let l: u32 = args.parse("--l", 5);
    let cp = CushionParams {
        n: args.parse("--n", CushionParams::APP.n),
        t1_ms: args.parse("--t1", CushionParams::APP.t1_ms),
        t2_ms: args.parse("--t2", CushionParams::APP.t2_ms),
        t3_ms: args.parse("--t3", CushionParams::APP.t3_ms),
        t4_ms: args.parse("--t4", CushionParams::APP.t4_ms),
        max: args.parse("--max", CushionParams::APP.max),
        hyst: args.parse("--hyst", CushionParams::APP.hyst),
        release_s: args.parse("--release", CushionParams::APP.release_s),
        q: args.parse("--q", CushionParams::APP.q),
    };
    AUDIO.store(true, Ordering::Relaxed);
    ARM_GATE.store(true, Ordering::Relaxed);
    LAG_ARM.store(true, Ordering::Relaxed);
    NO_STARVE.store(true, Ordering::Relaxed);
    EARLY_DROP.store(false, Ordering::Relaxed);
    PAUSE_MS.store((secs * 500.0) as u64, Ordering::Relaxed);
    println!(
        "cushtable: L {} {} s x {} seeds; audio pacer, arm gate, O2; A burst of 10 sets at {:.0} s; adaptive {:?}; factor {}",
        l,
        secs,
        seeds,
        secs / 2.0,
        cp,
        f64::from_bits(FACTOR.load(Ordering::Relaxed))
    );
    println!(
        "{:<4} {:<5} {:<3} | {:>6} {:>7} {:>6} {:>3} | {:>7} {:>7} {:>6} | {:>6} {:>6} {:>7} {:>7} {:>7} {:>8} {:>6} | {:>24} {:>6} | {:>9} | bad",
        "room", "link", "var", "subst", "stall/m", "press", "age", "others", "worst10", "osub%", "cuts/m", "forced", "cutms/m", "o1blk/m", "o1ms/m", "drop/m", "und/m", "cush 0/1/2/3/4 %", "chg/m", "catchup"
    );
    for room in rooms.split(',') {
        for link in links.split(',') {
            let (base, jit, spikes) = match link {
                "calm" => (20.0, 0.5, false),
                "noisy" => (26.0, 5.0, false),
                "harsh" => (40.0, 20.0, true),
                "awful" => (55.0, 35.0, true),   // KUCUK-2: a link worse than harsh (the 4-frame option's reason to exist)
                _ => (32.0, 12.0, true),
            };
            for v in variants.split(',') {
                let (mode, skip, comp) = match v {
                    "o1" => (CushionMode::Off, false, 0.25),
                    "f0" => (CushionMode::Fixed(0), true, 0.0),
                    "f1" => (CushionMode::Fixed(1), true, 0.0),
                    "f2" => (CushionMode::Fixed(2), true, 0.0),
                    "a0" | "a1" | "a2" | "a4" => (CushionMode::Adaptive(CushionParams { max: v[1..].parse().unwrap_or(2), ..cp }), true, 0.0),
                    _ => (CushionMode::Adaptive(cp), true, 0.0),
                };
                *CUSHION.lock().unwrap() = mode;
                SKIP.store(skip, Ordering::Relaxed);
                COMPRESS.store(f64::to_bits(comp), Ordering::Relaxed);
                let x = cushrow(room, l, secs, seeds, base, jit, spikes);
                let cu = if x.catchup_ms.is_empty() {
                    "never".to_string()
                } else {
                    format!("{:.0}", x.catchup_ms.iter().sum::<f64>() / x.catchup_ms.len() as f64)
                };
                println!(
                    "{:<4} {:<5} {:<3} | {:>5.1}% {:>7.0} {:>6.2} {:>3} | {:>7.4} {:>7.4} {:>6.2} | {:>6.1} {:>5.0}% {:>7.0} {:>7.0} {:>7.0} {:>8.0} {:>6.2} | {:>3.0}/{:>3.0}/{:>3.0}/{:>3.0}/{:>3.0} {:>6.2} | {:>6}ms{} | {}",
                    room, link, v, x.share * 100.0, x.stall_min, x.press_delay, x.age50, x.others_speed, x.others_wmin, x.others_sub * 100.0,
                    x.cuts_min, x.forced_share * 100.0, x.cut_ms_min, x.comp_blocks_min, x.comp_ms_min, x.drops_min, x.under_min,
                    x.cush[0] * 100.0, x.cush[1] * 100.0, x.cush[2] * 100.0, x.cush[3] * 100.0, x.cush[4] * 100.0, x.changes_min, cu,
                    if x.catchup_ms.len() < seeds as usize { format!(" ({}/{})", x.catchup_ms.len(), seeds) } else { String::new() }, x.bad
                );
                if args.has("--jit") && v == "ad" {
                    let tot: u64 = x.jit.iter().sum();
                    let pq = |p: f64| hist_q(&x.jit, p) * 4;
                    println!("      J (ms, 4-ms buckets) p10 {} p50 {} p90 {} p99 {} (n {})", pq(0.1), pq(0.5), pq(0.9), pq(0.99), tot);
                }
            }
        }
    }
}

fn main() {
    let args = Args::from_env();
    let secs: f64 = args.parse("--secs", 300.0);
    let seeds: u64 = args.parse("--seeds", 3);
    let room = args.get("--room").unwrap_or_else(|| "m2".into());
    let l: u32 = args.parse("--l", 5);
    let ppm: f64 = args.parse("--ppm", 0.0);
    let base: f64 = args.parse("--base", 32.0);
    let jit: f64 = args.parse("--jit", 12.0);
    let spikes = !args.has("--no-spikes");
    AUDIO.store(args.has("--audio"), Ordering::Relaxed);
    EARLY_DROP.store(args.has("--early-drop"), Ordering::Relaxed);
    MAX_STALE.store(args.parse("--max-stale", 30u64), Ordering::Relaxed);
    ARM_GATE.store(args.has("--arm-gate"), Ordering::Relaxed);
    LAG_ARM.store(args.has("--lag-arm"), Ordering::Relaxed);
    NO_STARVE.store(args.has("--no-starve-lag"), Ordering::Relaxed);
    COMPRESS.store(args.parse("--compress", 0.0f64).to_bits(), Ordering::Relaxed);
    IDLE.store(args.has("--idle"), Ordering::Relaxed);
    LAG_MARGIN.store(args.parse("--lag-margin", 0i64), Ordering::Relaxed);
    SPIKES.store(spikes, Ordering::Relaxed);
    MIN_Q.store(args.parse("--min-q", 1u64), Ordering::Relaxed);
    FACTOR.store(args.parse("--factor", 2.0f64).to_bits(), Ordering::Relaxed);
    match std::env::args().nth(1).unwrap_or_default().as_str() {
        "calib" => calib(secs),
        "sweep" => sweep(&room, l, secs, seeds, ppm, spikes),
        "detail" => detail(&room, l, secs, seeds, base, jit, spikes, !args.has("--b15-model"), ppm),
        "lsweep" => lsweep(&room, secs, seeds, base, jit, ppm),
        "fixtable" => fixtable(&args, secs, seeds, base, jit),
        "cushtable" => cushtable(&args, secs, seeds),
        _ => {
            eprintln!("modes: calib | sweep | detail | lsweep (see the doc comment)");
            std::process::exit(2)
        }
    }
}
