//! v3.1 L9 (V3_SONRASI #3, ACIK_ISLER AIR30-L9 / DC-1): validation of the
//! spike filter of the first game's key delay with `replaysim`.
//!
//! ```text
//! cargo run --offline --release --example l9_first_pick -- [--seeds 5] [--match-secs 300] [--json]
//! ```
//!
//! A room of three stations: two calm ones (20 and 26 ms) and station 0 with
//! the profile's link. The relay's view of each station's lobby is sampled
//! the way `Relay::l_input` and `SlotSessHist` see it: one datagram per DS
//! frame, the RTT of each arrival (`replaysim::deadline::SpikyLink`; a Wi-Fi
//! hold is a 17-ms window whose datagrams wait `hold` ms, the ones behind
//! them wait in order: hold and release). Per profile, lobby length, ceiling
//! and seed:
//!
//! - **old**: the 3.0 first pick, max(session rule, M5 replay) + the first
//!   game step: the session rule's p99.5 with the lobby's margin x2
//!   (`relay::session_l`), the M5 replay of the lobby (`compute_l_explained`);
//! - **new**: the same with L9's filter: the p99.5 at most the maximum outside
//!   an isolated spike (`SlotSessHist::spike_tail_ms`), the M5 history
//!   clipped to it (`relay::spike_clip_us`);
//! - **calm**: the new rule on the same lobby without its scripted holds
//!   (what "a lobby without the spike" picks);
//! - **steady**: the rule after the first match with a long history (margin
//!   x1 over the lobby plus 600 s of the match period, the M5 replay of its
//!   last 60 s, no first-game step): the L the room settles on;
//! - the match at old, new and steady L (`replaysim::run`, `--match-secs`):
//!   tick ratio (mean over stations) and the share of frames stalled; and
//!   with B15 late fill on at the new L (`run_deadline`, the recommended
//!   configuration): inputs replaced per minute for the spiky station and
//!   at most for the others.
//!
//! `L9_WHY=1` prints both rules' explanations of every choice (stderr).
//!
//! Checks (exit 1 on a failure): the new rule never picks more than the old
//! one; a lobby whose only spike is the scripted one gets `calm` (`one`, and
//! `rare` / `edge` when their own holds left the lobby without another
//! moment); a spike seen twice (`two`), an always slow link (`slow`), a
//! jittery link without an isolated spike (`r2like`) and a calm lobby keep
//! the old choice. `bad` and `sw5nov` (holds every 2 s / 6 s all session) are
//! the filter's known cost: a short lobby that happened to show their holds
//! at one moment only is taken as calm (their rows say how often and what
//! the first match then loses); the summary counts them.

use blt2_net::dsseq;
use blt2_net::relay::{compute_l_explained, session_l, spike_clip_us, LInput, SessMember, SlotSessHist, SESS_Q};
use blt2_net::replaysim::deadline::{run_deadline, DeadlineCfg, SpikyLink};
use blt2_net::replaysim::{run, DelayModel, Pacing, ReplayCfg};
use blt2_net::rng::Rng;
use blt2_net::util::Args;

const F_MS: f64 = 1000.0 / blt2_net::DS_FRAME_HZ;

/// Station 0's link: base RTT, exponential jitter per direction (mean), the
/// lobby's scripted holds (s, ms), and Poisson holds at `rate` per second
/// over the lobby and the match (ms each, uniform).
#[derive(Clone)]
struct Profile {
    name: &'static str,
    base_ms: f64,
    jit_ms: f64,
    lobby_holds: Vec<(f64, f64)>,
    rate: f64,
    hold_ms: (f64, f64),
    /// frequent bumps (+ms, uniform) lasting 20-60 ms, `bump_rate` per second
    bump_rate: f64,
    bump_ms: (f64, f64),
}

fn profiles() -> Vec<Profile> {
    let p = |name, base_ms, lobby_holds: Vec<(f64, f64)>, rate, hold_ms| Profile {
        name,
        base_ms,
        jit_ms: 1.0,
        lobby_holds,
        rate,
        hold_ms,
        bump_rate: 0.0,
        bump_ms: (0.0, 0.0),
    };
    vec![
        // a calm Wi-Fi, nothing else
        p("calm", 23.0, vec![], 0.0, (0.0, 0.0)),
        // AIR30-L9 (4 Nov): one 84-ms hold in the lobby; none in the match
        p("one", 23.0, vec![(0.55, 84.0)], 0.0, (0.0, 0.0)),
        // the same lobby; the match holds 84 ms once a minute / every 20 s
        p("rare", 23.0, vec![(0.55, 84.0)], 1.0 / 60.0, (84.0, 84.0)),
        p("edge", 23.0, vec![(0.55, 84.0)], 1.0 / 20.0, (84.0, 84.0)),
        // two holds in the lobby, far apart: seen twice, kept
        p("two", 23.0, vec![(0.25, 84.0), (0.75, 80.0)], 0.0, (0.0, 0.0)),
        // a hold every two seconds, lobby and match
        p("bad", 23.0, vec![], 0.5, (70.0, 100.0)),
        // 5 Nov Switch-like: p50 7 ms, ~95-ms holds every ~6 s all session (whole-session p99.5 ~100 ms)
        p("sw5nov", 7.0, vec![], 1.0 / 6.0, (90.0, 100.0)),
        // always slow
        p("slow", 90.0, vec![], 0.0, (0.0, 0.0)),
        // 6 Nov morning Switch-like (R2): p50 6 ms with frequent 20-40 ms bumps (p99.5 ~40), no isolated spike
        Profile { name: "r2like", base_ms: 6.0, jit_ms: 1.0, lobby_holds: vec![], rate: 0.0, hold_ms: (0.0, 0.0), bump_rate: 1.5, bump_ms: (18.0, 36.0) },
    ]
}

/// The hold / bump schedule of station 0 over [0, horizon) ms: (t0, t1, extra ms); the lobby's scripted holds at
/// their share of the lobby when `scripted`.
fn schedule(p: &Profile, rng: &mut Rng, lobby_ms: f64, horizon_ms: f64, scripted: bool) -> Vec<(f64, f64, f64)> {
    let mut v = Vec::new();
    if scripted {
        for (at, ms) in &p.lobby_holds {
            let t = at * lobby_ms;
            v.push((t, t + 17.0, *ms));
        }
    }
    let mut t = 0.0;
    while p.rate > 0.0 {
        t += rng.exp(1000.0 / p.rate);
        if t >= horizon_ms {
            break;
        }
        let h = rng.uniform(p.hold_ms.0, p.hold_ms.1);
        v.push((t, t + 17.0, h));
    }
    let mut t = 0.0;
    while p.bump_rate > 0.0 {
        t += rng.exp(1000.0 / p.bump_rate);
        if t >= horizon_ms {
            break;
        }
        let d = rng.uniform(20.0, 60.0);
        v.push((t, t + d, rng.uniform(p.bump_ms.0, p.bump_ms.1)));
    }
    v.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap());
    // overlapping entries: keep the first (SpikyLink looks at the last start before t)
    let mut out: Vec<(f64, f64, f64)> = Vec::new();
    for e in v {
        if out.last().map_or(true, |x| e.0 >= x.1) {
            out.push(e);
        }
    }
    out
}

/// The links of the room: station 0 with `sched` on its uplink, two calm ones.
fn links(p: &Profile, rng: &mut Rng, sched: Vec<(f64, f64, f64)>) -> (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
    let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
    let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
    for (k, base) in [p.base_ms, 20.0, 26.0].into_iter().enumerate() {
        let jit = if k == 0 { p.jit_ms } else { 1.0 };
        let s = if k == 0 { sched.clone() } else { Vec::new() };
        ups.push(Box::new(SpikyLink::new(rng, base / 2.0, jit, s, 1.0)));
        downs.push(Box::new(SpikyLink::new(rng, base / 2.0, jit, Vec::new(), 0.0)));
    }
    (ups, downs)
}

/// The relay's samples of each station over [0, secs): (arrival us, RTT us), one datagram per DS frame.
fn samples(ups: &mut [Box<dyn DelayModel>], downs: &mut [Box<dyn DelayModel>], secs: f64, t_off_us: u64) -> Vec<Vec<(u64, u32)>> {
    let mut out = Vec::new();
    for s in 0..ups.len() {
        let mut v = Vec::new();
        let mut k = 0u64;
        loop {
            let t = k as f64 * F_MS + s as f64 * 3.1;
            if t >= secs * 1000.0 {
                break;
            }
            let a = ups[s].arrival(t);
            let rtt = (a - t) + downs[s].sample_delay(a);
            v.push((t_off_us + (a * 1000.0) as u64, (rtt * 1000.0).max(1.0) as u32));
            k += 1;
        }
        out.push(v);
    }
    out
}

/// relay.rs l_input over loss-free samples (the last `window_s` of each), with L9's clip when `spike`.
fn input(st: &[Vec<(u64, u32)>], window_s: f64, spike: bool) -> LInput {
    let mut series = Vec::new();
    let mut all_rtt = Vec::new();
    let mut members = Vec::new();
    let mut spikes = Vec::new();
    let mut span_ok = true;
    for (slot, v) in st.iter().enumerate() {
        let last = v.last().map_or(0, |x| x.0);
        let from = last.saturating_sub((window_s * 1e6) as u64);
        let w: Vec<(u64, u32)> = v.iter().copied().filter(|x| x.0 >= from).collect();
        let clip = if spike { spike_clip_us(w.iter().copied()) } else { None };
        if let Some((top, c)) = clip {
            spikes.push((slot as u8, top, c, w.iter().filter(|x| x.1 > c).count() as u32));
        }
        let r = |x: &(u64, u32)| clip.map_or(x.1, |(_, c)| x.1.min(c));
        let span = w.last().map_or(0, |x| x.0).saturating_sub(w.first().map_or(0, |x| x.0));
        members.push((slot as u8, v.len(), w.len(), span as f64 / 1e6));
        if w.len() < 2 || span < 5_000_000 {
            span_ok = false;
        }
        let mut rows = Vec::new();
        for (i, x) in w.iter().enumerate() {
            let ow = r(x) as f64 / 2000.0;
            rows.push((x.0 as f64 / 1000.0 - ow, Some(ow)));
            if i + 1 < w.len() {
                all_rtt.push(r(x) as f64 / 1000.0);
            }
        }
        if let Some(t0) = rows.first().map(|x| x.0) {
            for x in rows.iter_mut() {
                x.0 -= t0;
            }
            series.push(rows);
        }
    }
    LInput { series, all_rtt, span_ok, members, spikes }
}

/// The session rule's members over the samples (in-match share `match_s`), the tail filtered when `spike`.
fn sess(st: &[Vec<(u64, u32)>], match_s: f64, spike: bool) -> Vec<SessMember> {
    st.iter()
        .enumerate()
        .map(|(slot, v)| {
            let mut h = SlotSessHist::new();
            for (t, r) in v {
                h.add(*t, *r, false);
            }
            SessMember {
                slot: slot as u8,
                p50_ms: h.quantile_ms(0.5),
                q_ms: if spike { h.spike_tail_ms(SESS_Q) } else { h.quantile_ms(SESS_Q) },
                total_s: h.total_us as f64 / 1e6,
                match_s,
            }
        })
        .collect()
}

/// The DS_OPEN choice: max(session rule, M5) in [2, max], plus the first game's step.
fn choose(st: &[Vec<(u64, u32)>], max: u32, spike: bool, first: bool, match_s: f64) -> u32 {
    let (ls, why_s) = session_l(&sess(st, match_s, spike), dsseq::L_MIN, max).unwrap_or((dsseq::L_MIN, String::new()));
    let (l0, why_m) = compute_l_explained(&input(st, 60.0, spike), dsseq::L_MIN, max);
    if std::env::var("L9_WHY").is_ok() {
        eprintln!("  spike {} first {}: session {} [{}] | M5 {} [{}]", spike, first, ls, why_s, l0, why_m);
    }
    let l = l0.max(ls).clamp(dsseq::L_MIN, max);
    if first && l > dsseq::L_MIN && l < max {
        l + 1
    } else {
        l
    }
}

struct MatchOut {
    speed: f64,
    stall_pct: f64,
}

fn play(p: &Profile, seed: u64, sched: &[(f64, f64, f64)], l: u32, secs: f64) -> MatchOut {
    let mut rng = Rng::derive(seed, 0x19);
    let (mut u, mut d) = links(p, &mut rng, sched.to_vec());
    let cfg = ReplayCfg { n: 3, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
    let r = run(&cfg, &mut u, &mut d);
    MatchOut { speed: r.speed_mean, stall_pct: 100.0 * r.stall_frames as f64 / (r.frames * 3.0).max(1.0) }
}

/// B15 late fill at `l`: replaced inputs per minute (station 0, the most of the others).
fn late(p: &Profile, seed: u64, sched: &[(f64, f64, f64)], l: u32, secs: f64) -> (f64, f64, f64) {
    let mut rng = Rng::derive(seed, 0x19);
    let (mut u, mut d) = links(p, &mut rng, sched.to_vec());
    let est = vec![p.base_ms + 2.0 * p.jit_ms, 22.0, 28.0];
    let mut dc = DeadlineCfg::recommended(est);
    dc.key_seed = seed;
    let cfg = ReplayCfg { n: 3, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
    let r = run_deadline(&cfg, &dc, &mut u, &mut d);
    let others = r.stations[1..].iter().map(|s| s.subst_per_min).fold(0.0, f64::max);
    let speed = r.relay_wins.iter().sum::<f64>() / r.relay_wins.len().max(1) as f64;
    (r.stations[0].subst_per_min, others, speed)
}

#[derive(serde::Serialize)]
struct Row {
    profile: &'static str,
    lobby_s: f64,
    ceiling: u32,
    seed: u64,
    old: u32,
    new: u32,
    calm: u32,
    steady: u32,
    speed_old: f64,
    speed_new: f64,
    speed_steady: f64,
    stall_old: f64,
    stall_new: f64,
    late_subst0: f64,
    late_subst_others: f64,
    late_speed: f64,
    lobby_holds: usize,
    pass: bool,
}

fn main() {
    let args = Args::from_env();
    let seeds: u64 = args.parse("--seeds", 5);
    let match_secs: f64 = args.parse("--match-secs", 300.0);
    let json = args.has("--json");
    let only = args.get("--profile");
    let mut rows = Vec::new();
    if !json {
        println!("| profile | lobby | ceiling | seed | old | new | calm | steady | match at old / new / steady (tick ratio; stalled %) | late fill at new: replaced/min st0, others; ratio | check |");
        println!("|---|---|---|---|---|---|---|---|---|---|---|");
    }
    for p in profiles() {
        if only.as_deref().map_or(false, |o| o != p.name) {
            continue;
        }
        for lobby_s in [7.0f64, 10.0, 26.0] {
            for ceiling in [5u32, 9] {
                for seed in 1..=seeds {
                    let lobby_ms = lobby_s * 1000.0;
                    let horizon = lobby_ms + 600_000.0 + 5_000.0;
                    let mut rs = Rng::derive(seed, 0x1a09);
                    let sched = schedule(&p, &mut rs, lobby_ms, horizon, true);
                    let mut rs2 = Rng::derive(seed, 0x1a09);
                    let sched_calm = schedule(&p, &mut rs2, lobby_ms, horizon, false);
                    // the lobby (scripted holds), the same lobby without them
                    let mut rl = Rng::derive(seed, 0x19);
                    let (mut u, mut d) = links(&p, &mut rl, sched.clone());
                    let lobby = samples(&mut u, &mut d, lobby_s, 1_000_000);
                    let mut rl = Rng::derive(seed, 0x19);
                    let (mut u, mut d) = links(&p, &mut rl, sched_calm.clone());
                    let lobby_calm = samples(&mut u, &mut d, lobby_s, 1_000_000);
                    let old = choose(&lobby, ceiling, false, true, 0.0);
                    let new = choose(&lobby, ceiling, true, true, 0.0);
                    let calm = choose(&lobby_calm, ceiling, true, true, 0.0);
                    // the long history: the lobby, then 600 s of the match period (the profile's own holds)
                    let mut rl = Rng::derive(seed, 0x19);
                    let (mut u, mut d) = links(&p, &mut rl, sched.clone());
                    let long = samples(&mut u, &mut d, lobby_s + 600.0, 1_000_000);
                    let steady = choose(&long, ceiling, false, false, 600.0);
                    // the match: the period after the lobby (holds shifted to start at 0)
                    let msched: Vec<(f64, f64, f64)> =
                        sched.iter().filter(|x| x.0 >= lobby_ms).map(|x| (x.0 - lobby_ms, x.1 - lobby_ms, x.2)).collect();
                    let mo = play(&p, seed, &msched, old, match_secs);
                    let mn = play(&p, seed, &msched, new, match_secs);
                    let ms = play(&p, seed, &msched, steady, match_secs);
                    let (l0, lo, lsp) = late(&p, seed, &msched, new, match_secs);
                    // the lobby's own (Poisson) holds and bumps besides the scripted ones
                    let own = sched_calm.iter().filter(|x| x.0 < lobby_ms).count();
                    let pass = new <= old
                        && match p.name {
                            "one" => new == calm,
                            "rare" | "edge" => own > 0 || new == calm,
                            "two" | "slow" | "r2like" | "calm" => new == old,
                            _ => true,
                        };
                    let row = Row {
                        profile: p.name,
                        lobby_s,
                        ceiling,
                        seed,
                        old,
                        new,
                        calm,
                        steady,
                        speed_old: mo.speed,
                        speed_new: mn.speed,
                        speed_steady: ms.speed,
                        stall_old: mo.stall_pct,
                        stall_new: mn.stall_pct,
                        late_subst0: l0,
                        late_subst_others: lo,
                        late_speed: lsp,
                        lobby_holds: own,
                        pass,
                    };
                    if !json {
                        println!(
                            "| {} | {:.0} s | {} ms | {} | {} | {} | {} | {} | {:.4} / {:.4} / {:.4}; {:.2} / {:.2} | {:.0}, {:.0}; {:.4} | {} |",
                            row.profile,
                            row.lobby_s,
                            blt2_net::lcap::shown_ms(row.ceiling),
                            row.seed,
                            row.old,
                            row.new,
                            row.calm,
                            row.steady,
                            row.speed_old,
                            row.speed_new,
                            row.speed_steady,
                            row.stall_old,
                            row.stall_new,
                            row.late_subst0,
                            row.late_subst_others,
                            row.late_speed,
                            if row.pass { "PASS" } else { "FAIL" }
                        );
                    }
                    rows.push(row);
                }
            }
        }
    }
    let failed = rows.iter().filter(|r| !r.pass).count();
    if json {
        println!("{}", serde_json::to_string_pretty(&rows).unwrap());
    } else {
        println!("{} rows, {} failed", rows.len(), failed);
        println!();
        println!("| profile | ceiling | rows | new < old | new = calm | new < steady | mean L old / new / steady | mean tick ratio at old / new / steady | late fill at new: replaced/min st0 (mean, max) |");
        println!("|---|---|---|---|---|---|---|---|---|");
        for p in profiles() {
            for c in [5u32, 9] {
                let v: Vec<&Row> = rows.iter().filter(|r| r.profile == p.name && r.ceiling == c).collect();
                if v.is_empty() {
                    continue;
                }
                let n = v.len() as f64;
                let mean = |f: &dyn Fn(&Row) -> f64| v.iter().map(|r| f(r)).sum::<f64>() / n;
                println!(
                    "| {} | {} ms | {} | {} | {} | {} | {:.1} / {:.1} / {:.1} | {:.4} / {:.4} / {:.4} | {:.0}, {:.0} |",
                    p.name,
                    blt2_net::lcap::shown_ms(c),
                    v.len(),
                    v.iter().filter(|r| r.new < r.old).count(),
                    v.iter().filter(|r| r.new == r.calm).count(),
                    v.iter().filter(|r| r.new < r.steady).count(),
                    mean(&|r| r.old as f64),
                    mean(&|r| r.new as f64),
                    mean(&|r| r.steady as f64),
                    mean(&|r| r.speed_old),
                    mean(&|r| r.speed_new),
                    mean(&|r| r.speed_steady),
                    mean(&|r| r.late_subst0),
                    v.iter().map(|r| r.late_subst0).fold(0.0, f64::max)
                );
            }
        }
    }
    if failed > 0 {
        std::process::exit(1);
    }
}
