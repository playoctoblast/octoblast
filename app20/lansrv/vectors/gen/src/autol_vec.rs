//! autol.txt: automatic L (net/blt2-net relay.rs compute_l_explained, session_l, SlotSessHist, parse_l_policy;
//! replaysim.rs run / recommend_l). Histories are generated from a compact spec with the crate's Rng (the
//! reader regenerates them), so the file stays small:
//!   seg = <seed>,<start_us>,<dur_us>,<period_us>,<jit_t_us>,<base_rtt_us>,<jitter_us>,<spike_pm>,<spike_us>,<loss_pm>,<zero_pm>[,<seq_step>]
//!       (seq_step, default 1 and then not written: how far seq moves per datagram; R-1's hostile seq jumps)
//!   member = <slot>/<L|P|N>/<prev segs joined by + or ->/<cur seg or ->   (L live session, P parked, N none)
//! Lines:
//!   lcase <min> <max> <history_s bits> <member;member;...> -> <series hash> <rtt hash> <span_ok> <members> | <L> <branch> <met> <per_l>
//!       members = slot:all:used:spanbits,...   per_l = L:speedbits:loopbits,... (- outside the replay branch)
//!   replay <series member> <n> <l> <E|P> <secs bits> <seed> <delta bits> <phases bits csv|-> -> <result>
//!   synth <seed> <n> <l> <base bits> <jit bits> <rate bits> <secs bits> -> <result>   (libm: Apple only)
//!   sess <seg> <in_match_pm> -> <total> <match> <samples> <last> <q50> <q99> <q995> <q999>
//!   srule <min> <max> <slot,p50,q,total,match bits ...> -> <L> <why> | none
//!   policy <l|-> <lmax> -> <debug> | err
//!   lcasex <fill_max> <replay_rows_max> <min> <max> <history_s bits> <members> -> <as lcase> | <why>
//!       the bounds as config (R-1 l_fill_max, R-1c l_replay_rows_max: compute_l_explained_max); branch 3 = the
//!       RTT-quantile rule for an input of more rows than the cap (R-1c)
//!   slink <seed> <n> <mode> <offset bits> -> <delay hash> <arrival hash> <lost> <ok>
//!       SeriesLink lookups (R-1b part 1, next_ok): a generated series (see slink_series) with long runs of lost
//!       samples, lost samples at the end (the wrap), or none received; 300 sample_delay and arrival calls
//!   lcasef <min> <max> <history_s bits> <members> -> <as lcase's first part> | <spikes> | <L> <why>
//!       v3.1 L9: l_input with the first game's spike filter (spike = true; spikes = slot:top_us:clip_us:clipped,...
//!       or -), compute_l_explained's L and explanation plus relay::spike_note
//!   sessf <seg>[+<seg>...] <in_match_pm> -> <q995> <sec top 1> <sec top 2> <spike_tail_ms(SESS_Q)>   (bits; L9)
//!       the segments' entries one after the other into one SlotSessHist (a calm lobby with held bursts)
//! The L-choice rule used here is compute_l_explained's own (the replay re-run with recommend_l is checked
//! against its L). The R-1c/R-1b lines are appended after the earlier ones, which stay as they were; so are the L9
//! lines, after them.

use blt2_net::relay::{
    compute_l_explained, compute_l_explained_max, parse_l_policy, session_l, spike_clip_us, spike_note, LInput,
    SessMember, SlotSessHist, L_FILL_MAX, L_REPLAY_ROWS_MAX, SESS_Q,
};
use blt2_net::replaysim::{recommend_l, run, DelayModel, Pacing, ReplayCfg, SeriesLink, SynthLink};
use blt2_net::rng::{hash64, Rng};
use std::collections::VecDeque;

use crate::Out;

#[derive(Clone, Copy)]
struct Seg {
    seed: u64,
    start: u64,
    dur: u64,
    period: u64,
    jit_t: u64,
    base: u64,
    jitter: u64,
    spike_pm: u64,
    spike: u64,
    loss_pm: u64,
    zero_pm: u64,
    seq_step: u32,
}

impl Seg {
    fn spec(&self) -> String {
        let s = format!(
            "{},{},{},{},{},{},{},{},{},{},{}",
            self.seed, self.start, self.dur, self.period, self.jit_t, self.base, self.jitter, self.spike_pm, self.spike, self.loss_pm, self.zero_pm
        );
        if self.seq_step == 1 {
            s
        } else {
            format!("{},{}", s, self.seq_step)
        }
    }
    /// (t_us, seq, rtt_us) entries, as the relay records them per accepted datagram
    fn entries(&self) -> VecDeque<(u64, u32, u32)> {
        let mut r = Rng::new(self.seed);
        let mut out = VecDeque::new();
        let mut t = self.start;
        let mut seq = 1u32;
        while t < self.start + self.dur {
            let mut rtt = self.base + r.below(self.jitter + 1);
            if r.below(1000) < self.spike_pm {
                rtt += r.below(self.spike + 1);
            }
            if r.below(1000) < self.zero_pm {
                rtt = 0;
            }
            let lost = r.below(1000) < self.loss_pm;
            if !lost {
                out.push_back((t, seq, rtt as u32));
            }
            seq = seq.wrapping_add(self.seq_step);
            t += self.period + r.below(self.jit_t + 1);
        }
        out
    }
}

#[derive(Clone)]
struct Member {
    slot: u8,
    kind: char,
    prev: Vec<Seg>,
    cur: Option<Seg>,
}

impl Member {
    fn spec(&self) -> String {
        let p: Vec<String> = self.prev.iter().map(|s| s.spec()).collect();
        format!(
            "{}/{}/{}/{}",
            self.slot,
            self.kind,
            if p.is_empty() { "-".into() } else { p.join("+") },
            self.cur.map_or("-".to_string(), |s| s.spec())
        )
    }
}

/// Verbatim logic of Relay::l_input (relay.rs at 77c6eb5 plus R-1's per-member fill budget L_FILL_MAX), with
/// the session / parked-history lookup replaced by the member's kind (L: prev + cur, P: prev only, N: not found).
fn l_input(members: &[Member], history_s: f64) -> LInput {
    l_input_fill(members, history_s, L_FILL_MAX, false)
}

/// [`l_input`] with the fill budget as config (RelayConfig::l_fill_max, v3 fdcee7f) and L9's first-game spike
/// filter (`spike`: an isolated spike clipped to the member's second highest second, relay::spike_clip_us).
fn l_input_fill(members: &[Member], history_s: f64, fill_max: u32, spike: bool) -> LInput {
    let mut series: Vec<Vec<(f64, Option<f64>)>> = Vec::new();
    let mut all_rtt: Vec<f64> = Vec::new();
    let mut span_ok = true;
    let mut mem_info: Vec<(u8, usize, usize, f64)> = Vec::new();
    let mut spikes: Vec<(u8, u32, u32, u32)> = Vec::new();
    let empty: VecDeque<(u64, u32, u32)> = VecDeque::new();
    for m in members {
        let prev_owned: Vec<VecDeque<(u64, u32, u32)>> = m.prev.iter().map(|s| s.entries()).collect();
        let cur_owned: VecDeque<(u64, u32, u32)> = m.cur.map_or(VecDeque::new(), |s| s.entries());
        let (prev, cur): (&[VecDeque<(u64, u32, u32)>], &VecDeque<(u64, u32, u32)>) = match m.kind {
            'L' => (prev_owned.as_slice(), &cur_owned),
            'P' if !prev_owned.is_empty() => (prev_owned.as_slice(), &empty),
            _ => continue,
        };
        let Some(last) = cur.back().or_else(|| prev.last().and_then(|g| g.back())) else {
            span_ok = false;
            continue;
        };
        let from = last.0.saturating_sub((history_s * 1e6) as u64);
        let mut segs: Vec<Vec<&(u64, u32, u32)>> = Vec::new();
        for seg in prev.iter().chain(std::iter::once(cur)) {
            let v: Vec<&(u64, u32, u32)> = seg.iter().filter(|x| x.0 >= from && x.2 > 0).collect();
            if !v.is_empty() {
                segs.push(v);
            }
        }
        let first_t = segs.first().and_then(|v| v.first()).map(|x| x.0);
        let last_t = segs.last().and_then(|v| v.last()).map(|x| x.0);
        let nsamp: usize = segs.iter().map(|v| v.len()).sum();
        let nall: usize = cur.len() + prev.iter().map(|g| g.len()).sum::<usize>();
        mem_info.push((m.slot, nall, nsamp, last_t.unwrap_or(0).saturating_sub(first_t.unwrap_or(0)) as f64 / 1e6));
        if nsamp < 2 || last_t.unwrap_or(0).saturating_sub(first_t.unwrap_or(0)) < 5_000_000 {
            span_ok = false;
        }
        let clip = if spike { spike_clip_us(segs.iter().flatten().map(|x| (x.0, x.2))) } else { None };
        if let Some((top, c)) = clip {
            let n = segs.iter().flatten().filter(|x| x.2 > c).count() as u32;
            spikes.push((m.slot, top, c, n));
        }
        let rtt = |x: &(u64, u32, u32)| clip.map_or(x.2, |(_, c)| x.2.min(c));
        let mut rows = Vec::new();
        let mut fill_left = fill_max;
        for h in &segs {
            for w in h.windows(2) {
                let (a, b) = (w[0], w[1]);
                let ow = rtt(a) as f64 / 2000.0;
                let ta = a.0 as f64 / 1000.0 - ow;
                rows.push((ta, Some(ow)));
                all_rtt.push(rtt(a) as f64 / 1000.0);
                let gap = b.1.saturating_sub(a.1);
                if gap > 1 && gap < 100_000 && gap - 1 <= fill_left {
                    fill_left -= gap - 1;
                    let tb = b.0 as f64 / 1000.0 - rtt(b) as f64 / 2000.0;
                    for k in 1..gap {
                        let t = ta + (tb - ta) * k as f64 / gap as f64;
                        rows.push((t, None));
                    }
                }
            }
            if let Some(x) = h.last() {
                rows.push((x.0 as f64 / 1000.0 - rtt(x) as f64 / 2000.0, Some(rtt(x) as f64 / 2000.0)));
            }
        }
        if !rows.is_empty() {
            let t0 = rows[0].0;
            for r in rows.iter_mut() {
                r.0 -= t0;
            }
            series.push(rows);
        }
    }
    LInput { series, all_rtt, span_ok, members: mem_info, spikes }
}

pub(crate) fn series_hash(series: &[Vec<(f64, Option<f64>)>]) -> u64 {
    let mut b = Vec::new();
    for s in series {
        b.extend_from_slice(&(s.len() as u64).to_le_bytes());
        for (t, d) in s {
            b.extend_from_slice(&t.to_bits().to_le_bytes());
            match d {
                Some(v) => {
                    b.push(1);
                    b.extend_from_slice(&v.to_bits().to_le_bytes());
                }
                None => b.push(0),
            }
        }
    }
    hash64(&b)
}

pub(crate) fn f64s_hash(v: &[f64]) -> u64 {
    let mut b = Vec::new();
    for x in v {
        b.extend_from_slice(&x.to_bits().to_le_bytes());
    }
    hash64(&b)
}

fn result_str(r: &blt2_net::replaysim::ReplayResult) -> String {
    let ticks: Vec<String> = r.ticks.iter().map(|t| t.to_string()).collect();
    let sh: Vec<String> = r.stall_hist.iter().map(|t| t.to_string()).collect();
    format!(
        "{} {} {} {} {} {} {} {} {} {}",
        ticks.join(","),
        r.speed_min.to_bits(),
        r.speed_mean.to_bits(),
        r.p_loop_exceed.to_bits(),
        sh.join(","),
        r.stall_frames,
        r.longest_stall,
        r.sets_composed,
        r.seq_asserts,
        r.frames.to_bits()
    )
}

fn seg(r: &mut Rng, start: u64, dur: u64, profile: u32) -> Seg {
    let seed = r.next_u64() >> 8;
    // profiles: 0 calm LAN, 1 Wi-Fi with spikes, 2 lossy, 3 internet-ish, 4 bad (outages), 5 zero-rtt mix
    let (period, jit_t, base, jitter, spike_pm, spike, loss_pm, zero_pm) = match profile {
        0 => (16_715, 300, 2_000, 4_000, 0, 0, 0, 0),
        1 => (16_715, 2_000, 4_000, 20_000, 15, 250_000, 5, 0),
        2 => (16_715, 1_000, 6_000, 10_000, 5, 80_000, 60, 0),
        3 => (33_430, 3_000, 30_000, 30_000, 10, 150_000, 10, 0),
        4 => (16_715, 5_000, 20_000, 60_000, 40, 400_000, 120, 0),
        _ => (16_715, 500, 3_000, 5_000, 2, 40_000, 2, 50),
    };
    Seg { seed, start, dur, period, jit_t, base, jitter, spike_pm, spike, loss_pm, zero_pm, seq_step: 1 }
}

fn lcase(o: &mut Out, members: &[Member], min: u32, max: u32, history_s: f64) {
    let input = l_input(members, history_s);
    let (l, why) = compute_l_explained(&input, min, max);
    let branch = if why.starts_with("no history") {
        0
    } else if why.starts_with("history < 5 s") {
        1
    } else {
        2
    };
    // the replay branch again with recommend_l (compute_l_explained's own setup), for per-L values
    let mut per = "-".to_string();
    let mut met = false;
    if branch == 2 {
        let n = input.series.len().min(8);
        let secs = input.series[..n]
            .iter()
            .map(|s| s.last().map(|x| x.0).unwrap_or(0.0) / 1000.0)
            .fold(f64::INFINITY, f64::min)
            .max(1.0);
        let series = &input.series;
        let mut mk = |l: u32| {
            let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed: 7, delta_ms: 8.0 };
            let ups: Vec<Box<dyn DelayModel>> =
                series[..n].iter().map(|s| Box::new(SeriesLink::new(s, 0.0)) as Box<dyn DelayModel>).collect();
            let downs: Vec<Box<dyn DelayModel>> =
                series[..n].iter().map(|s| Box::new(SeriesLink::new(s, 0.0)) as Box<dyn DelayModel>).collect();
            (cfg, ups, downs)
        };
        let rec = recommend_l(&mut mk, min, max);
        assert_eq!(rec.l, l, "recommend_l re-run must equal compute_l_explained");
        met = rec.met_targets;
        per = rec
            .per_l
            .iter()
            .map(|(l, s, p)| format!("{}:{}:{}", l, s.to_bits(), p.to_bits()))
            .collect::<Vec<_>>()
            .join(",");
    }
    let mi: Vec<String> =
        input.members.iter().map(|(s, a, u, sp)| format!("{}:{}:{}:{}", s, a, u, sp.to_bits())).collect();
    let ms: Vec<String> = members.iter().map(|m| m.spec()).collect();
    o.line(&format!(
        "lcase {} {} {} {} -> {} {} {} {} | {} {} {} {}",
        min,
        max,
        history_s.to_bits(),
        ms.join(";"),
        series_hash(&input.series),
        f64s_hash(&input.all_rtt),
        input.span_ok as u8,
        if mi.is_empty() { "-".into() } else { mi.join(",") },
        l,
        branch,
        met as u8,
        per
    ));
}

/// lcase with the bounds as config: the fill budget `fill_max` and the replay's row cap `rows_max`
/// (compute_l_explained_max; R-1c), plus the explanation.
#[allow(clippy::too_many_arguments)]
fn lcasex(o: &mut Out, members: &[Member], fill_max: u32, rows_max: usize, min: u32, max: u32, history_s: f64) {
    let input = l_input_fill(members, history_s, fill_max, false);
    let (l, why) = compute_l_explained_max(&input, min, max, rows_max);
    let branch = if why.starts_with("no history") {
        0
    } else if why.starts_with("history < 5 s") {
        1
    } else if why.starts_with("history of ") {
        3
    } else {
        2
    };
    let mut per = "-".to_string();
    let mut met = false;
    if branch == 2 {
        let n = input.series.len().min(8);
        let secs = input.series[..n]
            .iter()
            .map(|s| s.last().map(|x| x.0).unwrap_or(0.0) / 1000.0)
            .fold(f64::INFINITY, f64::min)
            .max(1.0);
        let series = &input.series;
        let mut mk = |l: u32| {
            let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed: 7, delta_ms: 8.0 };
            let ups: Vec<Box<dyn DelayModel>> =
                series[..n].iter().map(|s| Box::new(SeriesLink::new(s, 0.0)) as Box<dyn DelayModel>).collect();
            let downs: Vec<Box<dyn DelayModel>> =
                series[..n].iter().map(|s| Box::new(SeriesLink::new(s, 0.0)) as Box<dyn DelayModel>).collect();
            (cfg, ups, downs)
        };
        let rec = recommend_l(&mut mk, min, max);
        assert_eq!(rec.l, l, "recommend_l re-run must equal compute_l_explained_max");
        met = rec.met_targets;
        per = rec.per_l.iter().map(|(l, s, p)| format!("{}:{}:{}", l, s.to_bits(), p.to_bits())).collect::<Vec<_>>().join(",");
    }
    if rows_max == L_REPLAY_ROWS_MAX {
        assert_eq!(compute_l_explained(&input, min, max), (l, why.clone()));
    }
    let mi: Vec<String> =
        input.members.iter().map(|(s, a, u, sp)| format!("{}:{}:{}:{}", s, a, u, sp.to_bits())).collect();
    let ms: Vec<String> = members.iter().map(|m| m.spec()).collect();
    o.line(&format!(
        "lcasex {} {} {} {} {} {} -> {} {} {} {} | {} {} {} {} | {}",
        fill_max,
        rows_max,
        min,
        max,
        history_s.to_bits(),
        ms.join(";"),
        series_hash(&input.series),
        f64s_hash(&input.all_rtt),
        input.span_ok as u8,
        if mi.is_empty() { "-".into() } else { mi.join(",") },
        l,
        branch,
        met as u8,
        per,
        why
    ));
}

/// The measured series of an slink line: n samples ~4 ms apart (integer times, sorted), delays in half
/// milliseconds; which are lost depends on `mode`: 0 one run of n/2 in the middle, 1 the last 30 % (lookups there
/// wrap to the first sample), 2 all of them (1e9), 3 each with probability 0.97, 4 a run of 16,384 (the relay's
/// per-member fill budget) after the first sample, one received sample, then lost to the end.
fn slink_series(seed: u64, n: usize, mode: u32) -> Vec<(f64, Option<f64>)> {
    let mut r = Rng::new(seed);
    let mut t = 0.0f64;
    (0..n)
        .map(|k| {
            t += 4.0 + r.below(3) as f64;
            let d = 1.0 + r.below(40) as f64 * 0.5;
            let lost = match mode {
                0 => k >= n / 4 && k < n / 4 + n / 2,
                1 => k >= n - n * 3 / 10,
                2 => true,
                3 => r.chance(0.97),
                _ => (k >= 1 && k <= 16_384) || k > 16_385,
            };
            (t, if lost { None } else { Some(d) })
        })
        .collect()
}

/// SeriesLink lookups (R-1b part 1): sample_delay at 300 points spread over three spans (before, inside, after the
/// series: the map wraps them) and arrival at 300 increasing times.
fn slink(o: &mut Out, seed: u64, n: usize, mode: u32, offset: f64) {
    let s = slink_series(seed, n, mode);
    let lost = s.iter().filter(|x| x.1.is_none()).count();
    let mut l = SeriesLink::new(&s, offset);
    let span = s.last().map_or(1.0, |x| x.0) + 8.0;
    let mut r = Rng::new(seed ^ 0x51);
    let mut d = Vec::new();
    for _ in 0..300 {
        let t = r.uniform(-span, 2.0 * span);
        d.push(l.sample_delay(t));
    }
    let mut a = Vec::new();
    let mut t = -span;
    for _ in 0..300 {
        t += r.uniform(0.0, span / 100.0);
        a.push(l.arrival(t));
    }
    o.line(&format!(
        "slink {} {} {} {} -> {} {} {} {}",
        seed,
        n,
        mode,
        offset.to_bits(),
        f64s_hash(&d),
        f64s_hash(&a),
        lost,
        n - lost
    ));
}

pub fn gen() -> Out {
    let mut o = Out::new("autol", "automatic L: l_input, compute_l_explained, replaysim, session rule, policy");
    let mut r = Rng::new(0xA070);
    // ---- the L choice over generated histories
    o.line("# lcase: fixed shapes (no history, short, partial, full, parked, none, multi-segment)");
    lcase(&mut o, &[], 2, 9, 60.0);
    lcase(&mut o, &[Member { slot: 0, kind: 'L', prev: vec![], cur: None }], 2, 9, 60.0);
    let start = 1_000_000u64;
    for (profile, secs) in [(0u32, 3u64), (1, 3), (0, 12), (1, 20), (2, 15), (0, 61), (1, 62), (3, 30), (4, 25), (5, 10)] {
        let nm = 2 + (profile as usize % 3);
        let members: Vec<Member> = (0..nm)
            .map(|s| Member { slot: s as u8, kind: 'L', prev: vec![], cur: Some(seg(&mut r, start + s as u64 * 1_000, secs * 1_000_000, profile)) })
            .collect();
        lcase(&mut o, &members, 2, 9, 60.0);
    }
    // parked and none, multi-segment histories, other min/max
    for k in 0..14u32 {
        let nm = 1 + (r.below(8) as usize);
        let mut members = Vec::new();
        for s in 0..nm {
            let profile = r.below(6) as u32;
            let kind = match r.below(10) {
                0 => 'N',
                1 | 2 => 'P',
                _ => 'L',
            };
            let nprev = r.below(3) as usize;
            let mut t = start + r.below(2_000_000);
            let mut prev = Vec::new();
            for _ in 0..nprev {
                let d = 2_000_000 + r.below(20_000_000);
                prev.push(seg(&mut r, t, d, profile));
                t += d + r.below(3_000_000);
            }
            let cur = if kind == 'L' && r.below(5) != 0 {
                let d = 3_000_000 + r.below(40_000_000);
                Some(seg(&mut r, t, d, profile))
            } else {
                None
            };
            members.push(Member { slot: s as u8, kind, prev, cur });
        }
        let (min, max) = match k % 4 {
            0 => (2, 9),
            1 => (2, 6),
            2 => (3, 9),
            _ => (2, 2),
        };
        let hist = if k % 5 == 4 { 20.0 } else { 60.0 };
        lcase(&mut o, &members, min, max, hist);
    }
    // ---- direct replays (series links, both pacings, given phases)
    o.line("# replay");
    for k in 0..8u64 {
        let profile = (k % 6) as u32;
        let m = Member { slot: 0, kind: 'L', prev: vec![], cur: Some(seg(&mut r, start, 12_000_000, profile)) };
        let input = l_input(std::slice::from_ref(&m), 60.0);
        let s = &input.series[0];
        let n = 1 + (k % 4) as usize;
        let l = 2 + (k % 8) as u32;
        let pacing = if k % 2 == 0 { Pacing::Even } else { Pacing::Paired };
        let phases: Option<Vec<f64>> = if k % 3 == 0 { Some((0..n).map(|i| i as f64 * 3.25).collect()) } else { None };
        let secs = 8.5f64;
        let delta = if k % 4 == 3 { 0.0 } else { 8.0 };
        let cfg = ReplayCfg { n, l, pacing, seconds: secs, phases: phases.clone(), seed: 100 + k, delta_ms: delta };
        let mut ups: Vec<Box<dyn DelayModel>> =
            (0..n).map(|i| Box::new(SeriesLink::new(s, i as f64 * 777.0)) as Box<dyn DelayModel>).collect();
        let mut downs: Vec<Box<dyn DelayModel>> =
            (0..n).map(|i| Box::new(SeriesLink::new(s, i as f64 * 333.0 + 50.0)) as Box<dyn DelayModel>).collect();
        let res = run(&cfg, &mut ups, &mut downs);
        o.line(&format!(
            "replay {} {} {} {} {} {} {} {} -> {}",
            m.spec(),
            n,
            l,
            if pacing == Pacing::Even { "E" } else { "P" },
            secs.to_bits(),
            100 + k,
            delta.to_bits(),
            phases.map_or("-".to_string(), |p| p.iter().map(|x| x.to_bits().to_string()).collect::<Vec<_>>().join(",")),
            result_str(&res)
        ));
    }
    // ---- synthetic links (exponential jitter through libm's log)
    o.line("# synth (libm-dependent: checked where the reader's libm is the generator's)");
    for (seed, n, l, base, jit, rate) in [(1u64, 8usize, 3u32, 2.0f64, 3.0f64, 0.0f64), (2, 4, 5, 50.0, 0.0, 0.0), (3, 6, 4, 10.0, 6.0, 0.5)] {
        let secs = 10.0f64;
        let mut rng = Rng::new(seed);
        let h = secs * 1000.0 + 2000.0;
        let ups0: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        let mut downs0: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        for i in 0..n {
            let o2 = ups0[i].outages().to_vec();
            downs0[i].set_outages(o2);
        }
        let mut ups: Vec<Box<dyn DelayModel>> = ups0.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect();
        let mut downs: Vec<Box<dyn DelayModel>> = downs0.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect();
        let cfg = ReplayCfg { n, l, pacing: Pacing::Even, seconds: secs, phases: None, seed, delta_ms: 8.0 };
        let res = run(&cfg, &mut ups, &mut downs);
        o.line(&format!(
            "synth {} {} {} {} {} {} {} -> {}",
            seed,
            n,
            l,
            base.to_bits(),
            jit.to_bits(),
            rate.to_bits(),
            secs.to_bits(),
            result_str(&res)
        ));
    }
    // ---- session histograms and the session rule
    o.line("# sess / srule");
    for k in 0..12u64 {
        let profile = (k % 6) as u32;
        let mut sg = seg(&mut r, 1_000_000, 5_000_000 + k * 9_000_000, profile);
        if k % 4 == 3 {
            sg.period = 600_000; // gaps > SESS_WEIGHT_CAP: capped weights
        }
        if k % 6 == 5 {
            sg.period = 2_500_000; // gaps > SESS_GAP_RESET: weight 0
        }
        let pm = (k * 97) % 1000;
        let mut h = SlotSessHist::new();
        let mut rr = Rng::new(sg.seed ^ 0x55);
        for (t, _seq, rtt) in sg.entries() {
            h.add(t, rtt, rr.below(1000) < pm);
        }
        o.line(&format!(
            "sess {} {} -> {} {} {} {} {} {} {} {}",
            sg.spec(),
            pm,
            h.total_us,
            h.match_us,
            h.samples,
            h.last_us,
            h.quantile_ms(0.5).to_bits(),
            h.quantile_ms(0.99).to_bits(),
            h.quantile_ms(0.995).to_bits(),
            h.quantile_ms(0.999).to_bits()
        ));
    }
    for k in 0..16u64 {
        let nm = r.below(5) as usize;
        let ms: Vec<SessMember> = (0..nm)
            .map(|s| {
                let p50 = 1.0 + r.below(60) as f64;
                SessMember {
                    slot: s as u8,
                    p50_ms: p50,
                    q_ms: p50 + r.below(300) as f64,
                    total_s: r.below(1200) as f64 + if k % 3 == 0 { 0.5 } else { 0.0 },
                    match_s: r.below(900) as f64,
                }
            })
            .collect();
        let (min, max) = if k % 5 == 4 { (2, 20) } else if k % 5 == 3 { (3, 6) } else { (2, 9) };
        let desc: Vec<String> = ms
            .iter()
            .map(|m| format!("{},{},{},{},{}", m.slot, m.p50_ms.to_bits(), m.q_ms.to_bits(), m.total_s.to_bits(), m.match_s.to_bits()))
            .collect();
        let res = match session_l(&ms, min, max) {
            Some((l, why)) => format!("{} {}", l, why),
            None => "none".into(),
        };
        o.line(&format!("srule {} {} {} -> {}", min, max, if desc.is_empty() { "-".into() } else { desc.join(" ") }, res));
    }
    // ---- policy parser
    o.line("# policy");
    for (l, lmax) in [
        (None, 9u32),
        (None, 5),
        (Some("auto"), 9),
        (Some("auto"), 3),
        (Some("2"), 9),
        (Some("9"), 9),
        (Some("10"), 9),
        (Some("1"), 9),
        (Some("+4"), 9),
        (Some("x"), 9),
        (Some(""), 9),
        (None, 10),
        (None, 1),
    ] {
        let res = match parse_l_policy(l.map(|s| s.to_string()), lmax) {
            Ok(p) => format!("{:?}", p),
            Err(_) => "err".into(),
        };
        o.line(&format!("policy {} {} -> {}", l.map_or("-".to_string(), |s| format!("'{}'", s)), lmax, res));
    }
    // ---- R-1: the per-member lost-datagram fill budget (appended last so the lines above stay as they were)
    o.line("# lcase: R-1 lost-datagram fill budget (hostile seq jumps, the exact budget, real losses)");
    let fixed = |seed: u64, start: u64, n: u64, period: u64, loss_pm: u64, step: u32| Seg {
        seed,
        start,
        dur: n * period,
        period,
        jit_t: 0,
        base: 2_000,
        jitter: 3_000,
        spike_pm: 0,
        spike: 0,
        loss_pm,
        zero_pm: 0,
        seq_step: step,
    };
    let one = |sg: Seg| vec![Member { slot: 1, kind: 'L', prev: vec![], cur: Some(sg) }];
    let hist_max = L_FILL_MAX as u64; // = HIST_MAX
    // every seq +99,999 at HIST_MAX entries: nothing fits the budget (before R-1: ~1.6 G rows)
    lcase(&mut o, &one(fixed(0xF111, 1_000_000, hist_max, 3_000, 0, 99_999)), 2, 9, 60.0);
    // +5,000: three gaps fit, the rest stay unfilled
    lcase(&mut o, &one(fixed(0xF112, 1_000_000, hist_max, 3_000, 0, 5_000)), 2, 9, 60.0);
    // one lost datagram per pair over HIST_MAX + 1 entries: exactly the budget; then with random losses on top
    lcase(&mut o, &one(fixed(0xF113, 1_000_000, hist_max + 1, 3_000, 0, 2)), 2, 9, 60.0);
    lcase(&mut o, &one(fixed(0xF114, 1_000_000, hist_max + 1, 3_000, 30, 2)), 2, 9, 60.0);
    // a real lobby history (4 datagrams per frame, 6 % loss): unchanged by the budget
    lcase(&mut o, &one(fixed(0xF115, 1_000_000, 14_000, 4_179, 60, 1)), 2, 9, 60.0);
    // eight members with an earlier segment each (the budget is per member, across its segments), mixed steps
    let members: Vec<Member> = (0..8u8)
        .map(|s| {
            let step = [99_999u32, 9_000, 3, 1, 50_000, 2, 16_385, 4_096][s as usize];
            Member {
                slot: s,
                kind: if s == 5 { 'P' } else { 'L' },
                prev: vec![fixed(0xF120 + s as u64, 1_000_000, 3_000, 4_000, 10, step)],
                cur: if s == 5 { None } else { Some(fixed(0xF130 + s as u64, 14_000_000, 9_000, 4_000, 10, step)) },
            }
        })
        .collect();
    lcase(&mut o, &members, 2, 9, 60.0);
    // ---- R-1c (the replay's row cap) and the bounds as config (v3, RR-4), appended last
    o.line("# lcasex: R-1c replay row cap (below, at and above the cap; the default cap) and l_fill_max as config");
    let lobby = |r: &mut Rng, nm: usize, secs: u64, profile: u32| -> Vec<Member> {
        (0..nm)
            .map(|s| Member { slot: s as u8, kind: 'L', prev: vec![], cur: Some(seg(r, start + s as u64 * 1_000, secs * 1_000_000, profile)) })
            .collect()
    };
    let m3 = lobby(&mut r, 3, 12, 1);
    let rows3: usize = l_input(&m3, 60.0).series.iter().map(|s| s.len()).sum();
    for cap in [rows3 + 1, rows3, rows3 - 1, 600, L_REPLAY_ROWS_MAX] {
        lcasex(&mut o, &m3, L_FILL_MAX, cap, 2, 9, 60.0);
    }
    // a short history stays on the "< 5 s" rule (checked before the cap), no history stays the default
    let short = lobby(&mut r, 2, 3, 0);
    lcasex(&mut o, &short, L_FILL_MAX, 10, 2, 9, 60.0);
    lcasex(&mut o, &[], L_FILL_MAX, 10, 2, 9, 60.0);
    // eight members of a lossy lobby, the cap below their rows; min/max other than 2..9
    let m8 = lobby(&mut r, 8, 15, 4);
    lcasex(&mut o, &m8, L_FILL_MAX, 2_000, 3, 7, 60.0);
    lcasex(&mut o, &m8, L_FILL_MAX, 2_000, 2, 2, 20.0);
    // l_fill_max as config: R-1's hostile seq jumps with a smaller budget, then the cap on the filled rows
    let jumpy = vec![Member {
        slot: 1,
        kind: 'L',
        prev: vec![],
        cur: Some(Seg { seed: 0xF140, start: 1_000_000, dur: 6_000 * 3_000, period: 3_000, jit_t: 0, base: 2_000, jitter: 3_000, spike_pm: 0, spike: 0, loss_pm: 20, zero_pm: 0, seq_step: 37 }),
    }];
    for (fill, cap) in [(100u32, L_REPLAY_ROWS_MAX), (0, L_REPLAY_ROWS_MAX), (L_FILL_MAX, L_REPLAY_ROWS_MAX), (100, 6_000), (L_FILL_MAX, 50_000)] {
        lcasex(&mut o, &jumpy, fill, cap, 2, 9, 60.0);
    }
    // ---- R-1b part 1: SeriesLink lookups through runs of lost samples
    o.line("# slink: SeriesLink next_ok lookups (runs of lost samples, the wrap, nothing received)");
    for (seed, n, mode, off) in [
        (0x5E01u64, 400usize, 0u32, 0.0f64),
        (0x5E02, 400, 1, 0.0),
        (0x5E03, 401, 1, 123.25),
        (0x5E04, 300, 2, 0.0),
        (0x5E05, 2_000, 3, 0.0),
        (0x5E06, 2_000, 3, -77.5),
        (0x5E07, 20_000, 4, 0.0),
        (0x5E08, 1, 0, 0.0),
        (0x5E09, 2, 1, 5.0),
        (0x5E0A, 0, 0, 0.0),
    ] {
        slink(&mut o, seed, n, mode, off);
    }
    // ---- v3.1 L9: the first game's spike filter, appended last
    o.line("# lcasef / sessf: v3.1 L9 first-game spike filter (l_input with spike = true; SlotSessHist::spike_tail_ms)");
    let mut r9 = Rng::new(0x1A09);
    // a Wi-Fi lobby (20-29 ms, period one DS frame) with `spike_pm` per mille single-sample spikes up to `spike` us
    let wifi = |r: &mut Rng, start: u64, dur: u64, spike_pm: u64, spike: u64| Seg {
        seed: r.next_u64() >> 8,
        start,
        dur,
        period: 16_715,
        jit_t: 1_000,
        base: 20_000,
        jitter: 9_000,
        spike_pm,
        spike,
        loss_pm: 5,
        zero_pm: 0,
        seq_step: 1,
    };
    for k in 0..16u64 {
        let nm = 1 + r9.below(4) as usize;
        let members: Vec<Member> = (0..nm)
            .map(|s| {
                let pm = [0u64, 1, 2, 2, 3, 10][r9.below(6) as usize];
                let sp = 30_000 + r9.below(120_000);
                let t0 = start + s as u64 * 1_000;
                let d = 4_000_000 + r9.below(22_000_000);
                if k % 4 == 3 && s == 0 {
                    // an earlier session's segment and the live one; or the parked history alone
                    let a = wifi(&mut r9, t0, d, pm, sp);
                    let d2 = 3_000_000 + r9.below(8_000_000);
                    let b = wifi(&mut r9, t0 + d + 500_000, d2, pm, sp);
                    if k % 8 == 3 {
                        Member { slot: s as u8, kind: 'L', prev: vec![a], cur: Some(b) }
                    } else {
                        Member { slot: s as u8, kind: 'P', prev: vec![a, b], cur: None }
                    }
                } else {
                    Member { slot: s as u8, kind: 'L', prev: vec![], cur: Some(wifi(&mut r9, t0, d, pm, sp)) }
                }
            })
            .collect();
        let max = if k % 3 == 2 { 5 } else { 9 };
        lcasef(&mut o, &members, 2, max, if k % 5 == 4 { 20.0 } else { 60.0 });
    }
    // a held burst: `dur` us of `base` us RTT every DS frame
    let hold = |r: &mut Rng, start: u64, dur: u64, base: u64| Seg {
        seed: r.next_u64() >> 8,
        start,
        dur,
        period: 16_715,
        jit_t: 0,
        base,
        jitter: 0,
        spike_pm: 0,
        spike: 0,
        loss_pm: 0,
        zero_pm: 0,
        seq_step: 1,
    };
    for k in 0..30u64 {
        // 0: one Wi-Fi segment with single-sample spikes; 1: one hold in a calm lobby (filtered); 2: holds in two
        // seconds (kept); 3: one hold across a second boundary (one moment: filtered); 4: a hold less than a frame
        // above the rest (kept); 5: one hold, then more lobby than the 0.5 % it weighs (q below it anyway); from
        // k = 24 on: kind 1 on a lobby with single-sample bumps up to +20 ms (the outside maximum well above the
        // calm p99.5: the tail is the quantile without the spike's samples, not that maximum)
        let kind = if k >= 24 { 1 } else { k % 6 };
        let bumps = k >= 24;
        let lobby = 4_000_000 + r9.below(16_000_000);
        let hb = 60_000 + r9.below(90_000);
        let mut segs: Vec<Seg> = Vec::new();
        match kind {
            0 => {
                let pm = [0u64, 2, 10, 40][(k / 6) as usize % 4];
                let sp = 20_000 + r9.below(140_000);
                segs.push(wifi(&mut r9, 1_000_000, lobby, pm, sp));
            }
            1 | 3 | 4 | 5 => {
                let at = if kind == 3 { 1_000_000 + lobby / 2 / 1_000_000 * 1_000_000 + 960_000 } else { 1_000_000 + lobby / 2 };
                let (pm, sp) = if bumps { (5, 20_000) } else { (0, 0) };
                segs.push(wifi(&mut r9, 1_000_000, at - 1_000_000, pm, sp));
                let base = if kind == 4 { 29_000 + r9.below(14_000) } else { hb };
                segs.push(hold(&mut r9, at, 70_000, base + if bumps { 40_000 } else { 0 }));
                let tail = if kind == 5 { 60_000_000 } else { lobby / 2 };
                segs.push(wifi(&mut r9, at + 70_000 + 16_715, tail, pm, sp));
            }
            _ => {
                let a = 1_000_000 + lobby / 3;
                let b = a + 2_000_000 + lobby / 3;
                segs.push(wifi(&mut r9, 1_000_000, a - 1_000_000, 0, 0));
                segs.push(hold(&mut r9, a, 70_000, hb));
                segs.push(wifi(&mut r9, a + 70_000 + 16_715, b - a - 70_000 - 16_715, 0, 0));
                let hb2 = hb - r9.below(16_000);
                segs.push(hold(&mut r9, b, 70_000, hb2));
                segs.push(wifi(&mut r9, b + 70_000 + 16_715, lobby / 3, 0, 0));
            }
        }
        let ipm = (k * 131) % 1000;
        let mut h = SlotSessHist::new();
        let mut rr = Rng::new(segs[0].seed ^ 0x55);
        for sg in &segs {
            for (t, _seq, rtt) in sg.entries() {
                h.add(t, rtt, rr.below(1000) < ipm);
            }
        }
        let (s1, s2) = h.sec_top2_ms();
        let spec: Vec<String> = segs.iter().map(|x| x.spec()).collect();
        o.line(&format!(
            "sessf {} {} -> {} {} {} {}",
            spec.join("+"),
            ipm,
            h.quantile_ms(SESS_Q).to_bits(),
            s1.to_bits(),
            s2.to_bits(),
            h.spike_tail_ms(SESS_Q).to_bits()
        ));
    }
    o
}

/// L9: one lcasef line (the first game's spike filter on the M5 history).
fn lcasef(o: &mut Out, members: &[Member], min: u32, max: u32, history_s: f64) {
    let input = l_input_fill(members, history_s, L_FILL_MAX, true);
    let (l, why) = compute_l_explained(&input, min, max);
    let mi: Vec<String> =
        input.members.iter().map(|(s, a, u, sp)| format!("{}:{}:{}:{}", s, a, u, sp.to_bits())).collect();
    let sp: Vec<String> = input.spikes.iter().map(|(s, t, c, n)| format!("{}:{}:{}:{}", s, t, c, n)).collect();
    let ms: Vec<String> = members.iter().map(|m| m.spec()).collect();
    o.line(&format!(
        "lcasef {} {} {} {} -> {} {} {} {} | {} | {} {}{}",
        min,
        max,
        history_s.to_bits(),
        ms.join(";"),
        series_hash(&input.series),
        f64s_hash(&input.all_rtt),
        input.span_ok as u8,
        if mi.is_empty() { "-".into() } else { mi.join(",") },
        if sp.is_empty() { "-".into() } else { sp.join(",") },
        l,
        why,
        spike_note(&input)
    ));
}
