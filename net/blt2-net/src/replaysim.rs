//! Discrete-event replay of per-station latency series through the real
//! [`crate::dsseq::Sequencer`] (PLAN §3.6 "Choosing L", §4.2 `replay`).
//!
//! Station model (same as the [R3] model `cseq_sim.py`): every station
//! steps on its own timer, either one Step every F ("even") or two Steps
//! 1.5 ms apart every 2F ("paired", the SDL 1024-sample audio cadence).
//! A Step consumes set g if it has arrived (tick) and sends input g, which
//! the sequencer places in set g + L; otherwise the frame stalls. The
//! server composes as soon as the last input of a set arrives and sends it
//! to every station. Each link direction delivers in order.
//!
//! Delay sources: [`SynthLink`] reproduces `cseq_sim.Link` (base +
//! exponential jitter + Poisson outages of 100-300 ms with hold-and-release)
//! and [`SeriesLink`] replays a measured series (CSV, or the relay's own
//! history), where a lost sample means the data waits for the next
//! datagram that got through.

use std::cmp::Ordering;
use std::collections::BinaryHeap;

use crate::dsseq::{Sequencer, L_MAX, L_MIN};
use crate::rng::Rng;

/// B15 (PLAN §8.1 ruling 103): closing a set at a deadline, simulated
/// ([`deadline::run_deadline`]); [`run`] is unchanged.
pub mod deadline;

pub fn frame_ms() -> f64 {
    1000.0 / crate::DS_FRAME_HZ
}

/// One direction of one station's link.
pub trait DelayModel {
    /// Arrival time of a packet sent at `t` (ms), in-order per direction.
    fn arrival(&mut self, t: f64) -> f64;
    /// Instantaneous one-way delay at `t` for the loop criterion (no
    /// ordering side effects).
    fn sample_delay(&mut self, t: f64) -> f64;
}

/// cseq_sim.py `Link`.
pub struct SynthLink {
    base: f64,
    jit: f64,
    outages: Vec<(f64, f64)>,
    last: f64,
    rng: Rng,
}

impl SynthLink {
    /// `outage_rate_hz` Poisson outage starts, durations uniform in
    /// `dur_ms`, generated up to `horizon_ms`.
    pub fn new(
        rng: &mut Rng,
        base: f64,
        jit: f64,
        outage_rate_hz: f64,
        dur_ms: (f64, f64),
        horizon_ms: f64,
    ) -> Self {
        let mut outages = Vec::new();
        let mut t = 0.0;
        while outage_rate_hz > 0.0 && t < horizon_ms {
            t += rng.exp(1.0 / outage_rate_hz) * 1000.0;
            let d = rng.uniform(dur_ms.0, dur_ms.1);
            outages.push((t, t + d));
            t += d;
        }
        SynthLink {
            base,
            jit,
            outages,
            last: 0.0,
            rng: Rng::new(rng.next_u64()),
        }
    }

    pub fn outages(&self) -> &[(f64, f64)] {
        &self.outages
    }

    pub fn set_outages(&mut self, o: Vec<(f64, f64)>) {
        self.outages = o;
    }

    fn raw(&mut self, t: f64) -> f64 {
        let mut a = t + self.base + if self.jit > 0.0 { self.rng.exp(self.jit) } else { 0.0 };
        // outages are sorted; binary search the one that may contain t
        let i = self.outages.partition_point(|(o0, _)| *o0 <= t);
        if i > 0 {
            let (o0, o1) = self.outages[i - 1];
            if o0 <= t && t < o1 {
                a = a.max(o1 + self.base);
            }
        }
        a
    }
}

impl DelayModel for SynthLink {
    fn arrival(&mut self, t: f64) -> f64 {
        let a = self.raw(t).max(self.last);
        self.last = a;
        a
    }
    fn sample_delay(&mut self, t: f64) -> f64 {
        self.raw(t) - t
    }
}

/// A measured series: (send time ms, one-way delay ms or None = lost),
/// sorted by time.
pub struct SeriesLink {
    t: Vec<f64>,
    d: Vec<Option<f64>>,
    /// R-1b: `next_ok[k]` is the first index >= k whose sample got through
    /// (`NO_SAMPLE`: none up to the end), so a lookup that lands on a lost
    /// sample is O(1) instead of a scan through the run of lost samples (a
    /// relay history can hold a run of up to `relay::L_FILL_MAX` of them).
    next_ok: Vec<usize>,
    period: f64,
    last: f64,
    offset: f64,
    span: f64,
}

impl SeriesLink {
    /// `offset_ms` shifts the series (cyclically) so that one measured
    /// link can stand in for several independent stations.
    pub fn new(samples: &[(f64, Option<f64>)], offset_ms: f64) -> Self {
        let mut s: Vec<(f64, Option<f64>)> = samples.to_vec();
        s.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap_or(Ordering::Equal));
        let t: Vec<f64> = s.iter().map(|x| x.0).collect();
        let d: Vec<Option<f64>> = s.iter().map(|x| x.1).collect();
        let period = if t.len() >= 2 {
            ((t[t.len() - 1] - t[0]) / (t.len() - 1) as f64).max(0.1)
        } else {
            frame_ms()
        };
        let span = if t.is_empty() { 0.0 } else { t[t.len() - 1] - t[0] + period };
        let mut next_ok = vec![NO_SAMPLE; d.len()];
        let mut next = NO_SAMPLE;
        for k in (0..d.len()).rev() {
            if d[k].is_some() {
                next = k;
            }
            next_ok[k] = next;
        }
        SeriesLink {
            t,
            d,
            next_ok,
            period,
            last: 0.0,
            offset: offset_ms,
            span,
        }
    }

    pub fn span_ms(&self) -> f64 {
        self.span
    }

    fn map(&self, t: f64) -> f64 {
        if self.t.is_empty() {
            return t;
        }
        let base = self.t[0];
        let mut x = t + self.offset;
        if self.span > 0.0 {
            x = x.rem_euclid(self.span);
        }
        base + x
    }

    /// Delay for a packet sent at series time `x`, with lost samples
    /// meaning "wait for the next sample that got through".
    fn delay_series(&self, x: f64) -> f64 {
        if self.t.is_empty() {
            return 0.0;
        }
        let mut k = self.t.partition_point(|&tk| tk < x - self.period / 2.0);
        if k >= self.t.len() {
            k = self.t.len() - 1;
        }
        if let Some(d) = self.d[k] {
            return d;
        }
        // lost: next sample that got through, after k up to the end, else
        // (wrapped once) from the start; none at all: 1e9. R-1b: the same
        // sample and arithmetic as the scan this replaces, without the scan.
        let mut j = if k + 1 < self.t.len() { self.next_ok[k + 1] } else { NO_SAMPLE };
        let mut wrapped = 0.0;
        if j == NO_SAMPLE {
            j = self.next_ok[0];
            wrapped += self.span;
        }
        match self.d.get(j).copied().flatten() {
            Some(d) => {
                let wait = (self.t[j] + wrapped - x).max(0.0);
                wait + d
            }
            None => 1e9,
        }
    }
}

/// [`SeriesLink`]'s "no later sample got through".
const NO_SAMPLE: usize = usize::MAX;

impl DelayModel for SeriesLink {
    fn arrival(&mut self, t: f64) -> f64 {
        let x = self.map(t);
        let a = (t + self.delay_series(x)).max(self.last);
        self.last = a;
        a
    }
    fn sample_delay(&mut self, t: f64) -> f64 {
        self.delay_series(self.map(t))
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Pacing {
    Even,
    Paired,
}

#[derive(Clone, Debug)]
pub struct ReplayCfg {
    pub n: usize,
    pub l: u32,
    pub pacing: Pacing,
    pub seconds: f64,
    /// None: random phases uniform in [0, 2F) (cseq_sim); Some: given.
    pub phases: Option<Vec<f64>>,
    pub seed: u64,
    /// Local delay delta used by the loop criterion (PLAN §3.6), ms.
    pub delta_ms: f64,
}

#[derive(Clone, Debug, serde::Serialize)]
pub struct ReplayResult {
    pub l: u32,
    pub n: usize,
    pub frames: f64,
    pub ticks: Vec<u64>,
    pub speed_min: f64,
    pub speed_mean: f64,
    pub ticks_per_s_min: f64,
    /// Stall run lengths (frames), all stations: [1, 2, 3-5, 6-10, 11-30, 31-60, 61+].
    pub stall_hist: [u64; 7],
    pub stall_frames: u64,
    pub longest_stall: u64,
    /// Fraction of frames where max over stations of loop_s > L*F.
    pub p_loop_exceed: f64,
    pub sets_composed: u64,
    pub seq_asserts: u64,
}

pub const STALL_BUCKETS: [&str; 7] = ["1", "2", "3-5", "6-10", "11-30", "31-60", "61+"];

fn stall_bucket(len: u64) -> usize {
    match len {
        0 | 1 => 0,
        2 => 1,
        3..=5 => 2,
        6..=10 => 3,
        11..=30 => 4,
        31..=60 => 5,
        _ => 6,
    }
}

#[derive(PartialEq)]
struct Ev {
    t: f64,
    seq: u64,
    kind: EvKind,
}

#[derive(PartialEq)]
enum EvKind {
    Step(usize, u64),
    Input(usize, u64),
}

impl Eq for Ev {}
impl PartialOrd for Ev {
    fn partial_cmp(&self, o: &Self) -> Option<Ordering> {
        Some(self.cmp(o))
    }
}
impl Ord for Ev {
    fn cmp(&self, o: &Self) -> Ordering {
        // min-heap on (t, seq)
        o.t
            .partial_cmp(&self.t)
            .unwrap_or(Ordering::Equal)
            .then(o.seq.cmp(&self.seq))
    }
}

/// Run one replay. `ups[s]`/`downs[s]` are station s's links.
pub fn run(
    cfg: &ReplayCfg,
    ups: &mut [Box<dyn DelayModel>],
    downs: &mut [Box<dyn DelayModel>],
) -> ReplayResult {
    let n = cfg.n;
    assert!(n >= 1 && n <= 8 && ups.len() == n && downs.len() == n);
    let f = frame_ms();
    let l = cfg.l;
    let mut rng = Rng::derive(cfg.seed, 0x5eed);
    let phase: Vec<f64> = match &cfg.phases {
        Some(p) => p.clone(),
        None => (0..n).map(|_| rng.uniform(0.0, 2.0 * f)).collect(),
    };
    let step_time = |s: usize, k: u64| -> f64 {
        match cfg.pacing {
            Pacing::Even => phase[s] + k as f64 * f,
            Pacing::Paired => phase[s] + (k / 2) as f64 * 2.0 * f + (k % 2) as f64 * 1.5,
        }
    };
    let aids: Vec<u8> = (0..n as u8).collect();
    let bitmap: u16 = (1u16 << n) - 1;
    let (mut seq, _start) = Sequencer::open(l, bitmap, 32, &aids, false);
    // arrival[s][m]: arrival time of set m at station s (links are in
    // order per direction, so this is non-decreasing in m).
    let mut arrival: Vec<Vec<f64>> = vec![vec![0.0; l as usize]; n];
    let mut g: Vec<u64> = vec![0; n];
    let mut ticks = vec![0u64; n];
    let mut run_len = vec![0u64; n];
    let mut stall_hist = [0u64; 7];
    let mut stall_frames = 0u64;
    let mut longest = 0u64;
    let end = cfg.seconds * 1000.0;
    let mut heap = BinaryHeap::new();
    let mut evseq = 0u64;
    let mut push = |heap: &mut BinaryHeap<Ev>, t: f64, kind: EvKind| {
        evseq += 1;
        heap.push(Ev { t, seq: evseq, kind });
    };
    for s in 0..n {
        push(&mut heap, step_time(s, 0), EvKind::Step(s, 0));
    }
    let mut data = [0u8; 32];
    while let Some(ev) = heap.pop() {
        if ev.t > end {
            continue;
        }
        match ev.kind {
            EvKind::Step(s, k) => {
                let have = arrival[s]
                    .get(g[s] as usize)
                    .map_or(false, |&a| a <= ev.t);
                if have {
                    let a = ups[s].arrival(ev.t);
                    push(&mut heap, a, EvKind::Input(s, g[s]));
                    g[s] += 1;
                    ticks[s] += 1;
                    if run_len[s] > 0 {
                        stall_hist[stall_bucket(run_len[s])] += 1;
                        longest = longest.max(run_len[s]);
                        run_len[s] = 0;
                    }
                } else {
                    stall_frames += 1;
                    run_len[s] += 1;
                }
                push(&mut heap, step_time(s, k + 1), EvKind::Step(s, k + 1));
            }
            EvKind::Input(s, i) => {
                data[0] = s as u8;
                data[1..9].copy_from_slice(&i.to_le_bytes());
                if let Ok(sets) = seq.add_inputs(s as u8, i, &[&data[..]]) {
                    for set in sets {
                        for x in 0..n {
                            let a = downs[x].arrival(ev.t);
                            debug_assert_eq!(arrival[x].len() as u64, set.n);
                            arrival[x].push(a);
                        }
                    }
                }
            }
        }
    }
    for s in 0..n {
        if run_len[s] > 0 {
            stall_hist[stall_bucket(run_len[s])] += 1;
            longest = longest.max(run_len[s]);
        }
    }
    // loop criterion over frames
    let frames = end / f;
    let nf = frames as u64;
    let mut exceed = 0u64;
    let lf = l as f64 * f;
    for k in 0..nf {
        let t = k as f64 * f;
        let mut worst: f64 = 0.0;
        for s in 0..n {
            let lp = downs[s].sample_delay(t) + cfg.delta_ms + ups[s].sample_delay(t);
            worst = worst.max(lp);
        }
        if worst > lf {
            exceed += 1;
        }
    }
    let speeds: Vec<f64> = ticks.iter().map(|&t| t as f64 / frames).collect();
    let speed_min = speeds.iter().cloned().fold(f64::INFINITY, f64::min);
    let speed_mean = speeds.iter().sum::<f64>() / n as f64;
    ReplayResult {
        l,
        n,
        frames,
        ticks: ticks.clone(),
        speed_min,
        speed_mean,
        ticks_per_s_min: speed_min * crate::DS_FRAME_HZ,
        stall_hist,
        stall_frames,
        longest_stall: longest,
        p_loop_exceed: if nf > 0 { exceed as f64 / nf as f64 } else { 0.0 },
        sets_composed: seq.stats.sets_composed,
        seq_asserts: seq.asserts.total(),
    }
}

#[derive(Clone, Debug, serde::Serialize)]
pub struct LRecommendation {
    pub l: u32,
    /// true: smallest L meeting both targets; false: no L met them and the
    /// smallest L within 0.5% of the best speed was taken.
    pub met_targets: bool,
    pub per_l: Vec<(u32, f64, f64)>,
}

/// PLAN §3.6: smallest L in [lmin, lmax] with speed >= 99.5% and
/// P(max loop > L*F) <= 0.5%. If none qualifies, the smallest L whose speed
/// is within 0.5% of the speed at lmax (refinement: avoids paying L=10
/// input delay for outages that no L can hide). Speed and the loop
/// criterion are monotone in L, so both searches are binary.
pub fn recommend_l(
    mk: &mut dyn FnMut(u32) -> (ReplayCfg, Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>),
    lmin: u32,
    lmax: u32,
) -> LRecommendation {
    let lo0 = lmin.max(L_MIN);
    let hi0 = lmax.min(L_MAX).max(lo0);
    let mut memo: std::collections::BTreeMap<u32, (f64, f64)> = Default::default();
    let mut eval = |l: u32, memo: &mut std::collections::BTreeMap<u32, (f64, f64)>| -> (f64, f64) {
        if let Some(v) = memo.get(&l) {
            return *v;
        }
        let (cfg, mut u, mut d) = mk(l);
        let r = run(&cfg, &mut u, &mut d);
        memo.insert(l, (r.speed_min, r.p_loop_exceed));
        (r.speed_min, r.p_loop_exceed)
    };
    let ok = |v: (f64, f64)| v.0 >= 0.995 && v.1 <= 0.005;
    let top = eval(hi0, &mut memo);
    let (l, met) = if ok(top) {
        let (mut lo, mut hi) = (lo0, hi0);
        while lo < hi {
            let mid = (lo + hi) / 2;
            if ok(eval(mid, &mut memo)) {
                hi = mid;
            } else {
                lo = mid + 1;
            }
        }
        (lo, true)
    } else {
        let target = top.0 - 0.005;
        let (mut lo, mut hi) = (lo0, hi0);
        while lo < hi {
            let mid = (lo + hi) / 2;
            if eval(mid, &mut memo).0 >= target {
                hi = mid;
            } else {
                lo = mid + 1;
            }
        }
        (lo, false)
    };
    LRecommendation {
        l,
        met_targets: met,
        per_l: memo.into_iter().map(|(l, v)| (l, v.0, v.1)).collect(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn synth(n: usize, base: f64, jit: f64, rate: f64, seed: u64, secs: f64) -> (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
        let mut rng = Rng::new(seed);
        let h = secs * 1000.0 + 2000.0;
        let mut ups: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        let mut downs: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        for i in 0..n {
            let o = ups[i].outages().to_vec();
            downs[i].set_outages(o);
        }
        let _ = &mut ups;
        (
            ups.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
            downs.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
        )
    }

    #[test]
    fn clean_lan_full_speed_at_l3() {
        let (mut u, mut d) = synth(8, 2.0, 3.0, 0.0, 1, 30.0);
        let cfg = ReplayCfg {
            n: 8,
            l: 3,
            pacing: Pacing::Even,
            seconds: 30.0,
            phases: None,
            seed: 1,
            delta_ms: 8.0,
        };
        let r = run(&cfg, &mut u, &mut d);
        assert!(r.speed_min > 0.99, "{:?}", r.speed_min);
        assert_eq!(r.seq_asserts, 0);
    }

    #[test]
    fn constant_rtt_needs_l() {
        // 100 ms RTT, no jitter, aligned phases: L*F must cover 100 ms
        for (l, expect_full) in [(5u32, false), (6, true)] {
            let (mut u, mut d) = synth(4, 50.0, 0.0, 0.0, 2, 20.0);
            let cfg = ReplayCfg {
                n: 4,
                l,
                pacing: Pacing::Even,
                seconds: 20.0,
                phases: Some(vec![0.0; 4]),
                seed: 1,
                delta_ms: 0.0,
            };
            let r = run(&cfg, &mut u, &mut d);
            assert_eq!(r.speed_min > 0.99, expect_full, "L={} speed {}", l, r.speed_min);
        }
    }

    #[test]
    fn series_link_lost_waits_for_next() {
        let f = frame_ms();
        let s: Vec<(f64, Option<f64>)> = (0..100)
            .map(|k| (k as f64 * f, if (10..20).contains(&k) { None } else { Some(5.0) }))
            .collect();
        let mut l = SeriesLink::new(&s, 0.0);
        let a = l.arrival(12.0 * f);
        assert!((a - (20.0 * f + 5.0)).abs() < 1e-6, "{}", a);
        let a2 = l.arrival(30.0 * f);
        assert!((a2 - (30.0 * f + 5.0)).abs() < 1e-6);
    }

    /// R-1b oracle: `SeriesLink::delay_series` as it was before the
    /// `next_ok` index (a linear scan through the run of lost samples).
    fn delay_series_scan(l: &SeriesLink, x: f64) -> f64 {
        if l.t.is_empty() {
            return 0.0;
        }
        let mut k = l.t.partition_point(|&tk| tk < x - l.period / 2.0);
        if k >= l.t.len() {
            k = l.t.len() - 1;
        }
        if let Some(d) = l.d[k] {
            return d;
        }
        let mut j = k + 1;
        let mut wrapped = 0.0;
        for _ in 0..l.t.len() {
            if j >= l.t.len() {
                j = 0;
                wrapped += l.span;
            }
            if let Some(d) = l.d[j] {
                let wait = (l.t[j] + wrapped - x).max(0.0);
                return wait + d;
            }
            j += 1;
        }
        1e9
    }

    /// The pre-R-1b `SeriesLink` as a [`DelayModel`] (same `map`, the scan).
    struct ScanLink(SeriesLink);

    impl DelayModel for ScanLink {
        fn arrival(&mut self, t: f64) -> f64 {
            let x = self.0.map(t);
            let a = (t + delay_series_scan(&self.0, x)).max(self.0.last);
            self.0.last = a;
            a
        }
        fn sample_delay(&mut self, t: f64) -> f64 {
            delay_series_scan(&self.0, self.0.map(t))
        }
    }

    /// A random measured series: lengths 0..~2,500 (sometimes one run of
    /// 16,384 lost samples, the relay's per-member fill budget), sorted or
    /// not, repeated times, lost samples alone, in long runs, all or none,
    /// and delay edge values (0, -0, tiny, huge, negative).
    fn random_series(rng: &mut Rng) -> Vec<(f64, Option<f64>)> {
        let n = match rng.below(10) {
            0 => rng.below(3) as usize,
            1..=5 => 1 + rng.below(40) as usize,
            6..=8 => 40 + rng.below(400) as usize,
            _ => 400 + rng.below(2_000) as usize,
        };
        let period = [0.05, 1.0, 3.66, 16.7, 250.0][rng.below(5) as usize];
        let t0 = [0.0, -500.0, 1e6, rng.uniform(-1e4, 1e4)][rng.below(4) as usize];
        let tmode = rng.below(4);
        let mut t = t0;
        let mut ts: Vec<f64> = (0..n)
            .map(|k| match tmode {
                0 => t0 + k as f64 * period,
                1 => {
                    // sorted, with repeats
                    if !rng.chance(0.2) {
                        t += rng.exp(period);
                    }
                    t
                }
                2 => t0 + rng.uniform(0.0, n as f64 * period),
                _ => (t0 + k as f64 * period + rng.uniform(-2.0, 2.0) * period).round(),
            })
            .collect();
        let dmode = rng.below(6);
        let p_lost = [0.0, 0.03, 0.3, 0.7, 0.97, 1.0][rng.below(6) as usize];
        let mut lost_run = false;
        let mut d: Vec<Option<f64>> = (0..n)
            .map(|_| {
                let lost = match dmode {
                    0 => false,
                    1 => true,
                    2 | 3 => rng.chance(p_lost),
                    _ => {
                        // bursts: long runs of lost samples
                        if rng.chance(if lost_run { 0.02 } else { 0.05 }) {
                            lost_run = !lost_run;
                        }
                        lost_run
                    }
                };
                if lost {
                    return None;
                }
                Some(match rng.below(12) {
                    0 => 0.0,
                    1 => -0.0,
                    2 => 1e-300,
                    3 => 1e300,
                    4 => -rng.uniform(0.0, 50.0),
                    5 => 1.0,
                    _ => rng.uniform(0.0, 400.0),
                })
            })
            .collect();
        if n >= 2 && rng.chance(0.03) {
            // one run of 16,384 lost samples between two received ones
            let (a, b) = (ts[0], ts[n - 1]);
            let gap = 16_384;
            let mut tt = vec![a];
            let mut dd = vec![d[0].or(Some(2.0))];
            for k in 1..gap {
                tt.push(a + (b - a) * k as f64 / gap as f64);
                dd.push(None);
            }
            tt.push(b);
            dd.push(d[n - 1].or(Some(3.0)));
            ts = tt;
            d = dd;
        }
        ts.into_iter().zip(d).collect()
    }

    /// R-1b: the `next_ok` lookup returns bit for bit what the scan did,
    /// for lookups anywhere (inside, around and far outside the series,
    /// exact sample times, +-inf, NaN) and through `arrival`'s ordering.
    #[test]
    fn series_link_lookup_matches_the_scan_bit_for_bit() {
        let mut rng = Rng::new(0x51b);
        let (mut lookups, mut lost_lookups, mut wraps, mut none_found) = (0u64, 0u64, 0u64, 0u64);
        for case in 0..6_000 {
            let s = random_series(&mut rng);
            let offset = [0.0, 0.0, 17.3, -40.0, 1e5, rng.uniform(-1e3, 1e3)][rng.below(6) as usize];
            let mut new = SeriesLink::new(&s, offset);
            let mut old = ScanLink(SeriesLink::new(&s, offset));
            let (lo, hi) = (
                new.t.first().copied().unwrap_or(0.0) - new.span - 10.0,
                new.t.last().copied().unwrap_or(0.0) + new.span + 10.0,
            );
            let mut xs: Vec<f64> = (0..40).map(|_| rng.uniform(lo, hi)).collect();
            for _ in 0..10 {
                if !new.t.is_empty() {
                    let k = rng.below(new.t.len() as u64) as usize;
                    let p = new.period;
                    xs.extend([new.t[k], new.t[k] + p / 2.0, new.t[k] - p / 2.0, new.t[k] + 1e-9]);
                }
            }
            xs.extend([f64::INFINITY, f64::NEG_INFINITY, f64::NAN, 0.0, -0.0]);
            for &x in &xs {
                let (a, b) = (new.delay_series(x), delay_series_scan(&new, x));
                assert_eq!(a.to_bits(), b.to_bits(), "case {} x {} -> {} vs scan {}", case, x, a, b);
                lookups += 1;
                if !new.t.is_empty() {
                    let k = new.t.partition_point(|&tk| tk < x - new.period / 2.0).min(new.t.len() - 1);
                    if new.d[k].is_none() {
                        lost_lookups += 1;
                        if new.next_ok.get(k + 1).map_or(true, |&j| j == NO_SAMPLE) {
                            wraps += 1;
                        }
                        if new.next_ok[0] == NO_SAMPLE {
                            none_found += 1;
                        }
                    }
                }
            }
            // arrival (ordered, stateful) and sample_delay through `map`
            let mut t = rng.uniform(-100.0, 100.0);
            for _ in 0..60 {
                t += rng.exp(new.period.max(1.0) * 3.0);
                let (a, b) = (new.arrival(t), old.arrival(t));
                assert_eq!(a.to_bits(), b.to_bits(), "case {} arrival({})", case, t);
                let u = rng.uniform(lo, hi);
                let (a, b) = (new.sample_delay(u), old.sample_delay(u));
                assert_eq!(a.to_bits(), b.to_bits(), "case {} sample_delay({})", case, u);
            }
        }
        eprintln!("lookups {} on lost samples {} wrapped {} none got through {}", lookups, lost_lookups, wraps, none_found);
        // the generator reaches every branch
        assert!(lost_lookups > 10_000 && wraps > 1_000 && none_found > 1_000);
    }

    /// R-1b: whole replays (the relay's use: `run` over every L of
    /// `recommend_l`) give the same result with the index as with the scan,
    /// on relay-shaped histories (losses, outages, a 16,384-row hole).
    #[test]
    fn replay_with_the_index_matches_the_scan() {
        let mut rng = Rng::new(0x51b2);
        let f = frame_ms();
        for case in 0..160 {
            let n = 1 + rng.below(8) as usize;
            let secs = rng.uniform(2.0, 12.0);
            let series: Vec<Vec<(f64, Option<f64>)>> = (0..n)
                .map(|m| {
                    if case % 7 == 3 && m == 0 {
                        // the R-1b shape: two samples `secs` apart, 16,383 lost between
                        let mut v = vec![(0.0, Some(1.0))];
                        for k in 1..16_384 {
                            v.push((secs * 1000.0 * k as f64 / 16_384.0, None));
                        }
                        v.push((secs * 1000.0, Some(1.0)));
                        return v;
                    }
                    if case % 5 == 1 {
                        return random_series(&mut rng);
                    }
                    let rate = [60.0, 150.0, 290.0][rng.below(3) as usize];
                    let p = [0.0, 0.03, 0.2][rng.below(3) as usize];
                    let base = rng.uniform(1.0, 60.0);
                    let out0 = rng.uniform(0.0, secs * 1000.0);
                    let out1 = out0 + rng.uniform(0.0, 2_000.0);
                    (0..(rate * secs) as usize)
                        .map(|k| {
                            let t = k as f64 * 1000.0 / rate;
                            let lost = rng.chance(p) || (out0..out1).contains(&t);
                            (t, if lost { None } else { Some(base + rng.exp(5.0)) })
                        })
                        .collect()
                })
                .collect();
            for l in [2u32, 4, 9] {
                let cfg = ReplayCfg {
                    n,
                    l,
                    pacing: if case % 2 == 0 { Pacing::Even } else { Pacing::Paired },
                    seconds: secs,
                    phases: None,
                    seed: 7 + case,
                    delta_ms: 8.0,
                };
                let mk_new = |v: &Vec<Vec<(f64, Option<f64>)>>| -> Vec<Box<dyn DelayModel>> {
                    v.iter().map(|s| Box::new(SeriesLink::new(s, 0.0)) as Box<dyn DelayModel>).collect()
                };
                let mk_old = |v: &Vec<Vec<(f64, Option<f64>)>>| -> Vec<Box<dyn DelayModel>> {
                    v.iter().map(|s| Box::new(ScanLink(SeriesLink::new(s, 0.0))) as Box<dyn DelayModel>).collect()
                };
                let a = run(&cfg, &mut mk_new(&series), &mut mk_new(&series));
                let b = run(&cfg, &mut mk_old(&series), &mut mk_old(&series));
                let key = |r: &ReplayResult| {
                    (
                        r.ticks.clone(),
                        r.speed_min.to_bits(),
                        r.speed_mean.to_bits(),
                        r.stall_hist,
                        r.stall_frames,
                        r.longest_stall,
                        r.p_loop_exceed.to_bits(),
                        r.sets_composed,
                        r.seq_asserts,
                    )
                };
                assert_eq!(key(&a), key(&b), "case {} L {} (frame {} ms)", case, l, f);
            }
        }
    }
}
