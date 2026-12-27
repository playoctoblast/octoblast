//! Network impairment for tests (PLAN §4.1 "Impairment for tests"), one
//! [`Impairer`] per direction of a link.
//!
//! Spec string (comma separated `key=value`; also accepts the plan's
//! `ge(p,r)` / `outage(period,len)` call forms):
//!
//! | key | meaning |
//! |---|---|
//! | `delay=MS` | base one-way delay |
//! | `jitter=MS` | uniform +-MS added per packet (independent per packet, so it can reorder) |
//! | `jitter_exp=MS` | exponential jitter with mean MS (cseq_sim model) |
//! | `fifo=1` | keep per-direction order (delivery time = max(prev, t)) |
//! | `loss=P` | Bernoulli loss probability |
//! | `ge=P:R` | Gilbert-Elliott: P(G->B)=P, P(B->G)=R per packet; loss 100% in B |
//! | `geloss=AVG:BURST` | GE from mean loss AVG and mean burst length BURST packets |
//! | `reorder=P:MS` | with probability P add MS extra delay |
//! | `dup=P` | duplicate with probability P |
//! | `outage=PERIOD_MS:LEN_MS[:hold]` | one outage of LEN every PERIOD (random phase); packets dropped, or held until the end with `:hold` |
//! | `poutage=RATE_HZ:MIN_MS:MAX_MS[:hold]` | Poisson outages (cseq_sim model) |
//! | `start=MS` | outages begin MS after the link starts (the relay: the peer's first datagram); before that only delay/jitter/loss apply (U3I-7: a calm lobby, then a spiky match) |
//! | `stop=MS` | no outage starts MS or later after the link starts (U3I-7 round mode: a spiky stretch, then calm again) |
//! | `seed=N` | RNG seed |
//!
//! Example (gate): `delay=50,jitter=10,geloss=0.02:4,outage=20000:300`.

use std::cmp::Reverse;
use std::collections::BinaryHeap;

use crate::rng::Rng;

#[derive(Clone, Debug, PartialEq)]
pub enum OutageMode {
    Drop,
    Hold,
}

#[derive(Clone, Debug, PartialEq)]
pub enum OutageSchedule {
    None,
    Periodic {
        period_us: u64,
        len_us: u64,
        phase_us: Option<u64>,
    },
    Poisson {
        rate_hz: f64,
        min_us: u64,
        max_us: u64,
    },
}

#[derive(Clone, Debug, PartialEq)]
pub struct ImpairConfig {
    pub delay_us: u64,
    pub jitter_us: u64,
    pub jitter_exp_us: u64,
    pub fifo: bool,
    pub loss: f64,
    /// Gilbert-Elliott (p: G->B, r: B->G).
    pub ge: Option<(f64, f64)>,
    pub reorder: Option<(f64, u64)>,
    pub dup: f64,
    pub outage: OutageSchedule,
    pub outage_mode: OutageMode,
    /// Outages begin this long after the link starts ([`OutagePlan::delayed`]).
    pub start_us: u64,
    /// No outage starts this long or later after the link starts
    /// ([`OutagePlan::stopped`]); 0 = never stops.
    pub stop_us: u64,
    pub seed: u64,
}

impl Default for ImpairConfig {
    fn default() -> Self {
        ImpairConfig {
            delay_us: 0,
            jitter_us: 0,
            jitter_exp_us: 0,
            fifo: false,
            loss: 0.0,
            ge: None,
            reorder: None,
            dup: 0.0,
            outage: OutageSchedule::None,
            outage_mode: OutageMode::Drop,
            start_us: 0,
            stop_us: 0,
            seed: 1,
        }
    }
}

impl ImpairConfig {
    pub fn is_noop(&self) -> bool {
        self.delay_us == 0
            && self.jitter_us == 0
            && self.jitter_exp_us == 0
            && self.loss == 0.0
            && self.ge.is_none()
            && self.reorder.is_none()
            && self.dup == 0.0
            && self.outage == OutageSchedule::None
    }

    /// Parse a spec string (see module docs).
    pub fn parse(spec: &str) -> Result<ImpairConfig, String> {
        let mut c = ImpairConfig::default();
        let norm = spec
            .replace("ge(", "ge=")
            .replace("outage(", "outage=")
            .replace(')', "");
        // inside call forms the separator was ','; turn "ge=a,b" into "ge=a:b"
        let mut parts: Vec<String> = Vec::new();
        for tok in norm.split(',') {
            let tok = tok.trim();
            if tok.is_empty() {
                continue;
            }
            if !tok.contains('=') {
                if let Some(last) = parts.last_mut() {
                    last.push(':');
                    last.push_str(tok);
                    continue;
                }
                return Err(format!("bad token '{}'", tok));
            }
            parts.push(tok.to_string());
        }
        let ms = |v: &str| -> Result<u64, String> {
            v.parse::<f64>()
                .map(|x| (x * 1000.0).round() as u64)
                .map_err(|_| format!("bad number '{}'", v))
        };
        let num = |v: &str| -> Result<f64, String> {
            v.parse::<f64>().map_err(|_| format!("bad number '{}'", v))
        };
        for p in parts {
            let (k, v) = p.split_once('=').unwrap();
            let f: Vec<&str> = v.split(':').collect();
            match k {
                "delay" => c.delay_us = ms(v)?,
                "jitter" => c.jitter_us = ms(v)?,
                "jitter_exp" => c.jitter_exp_us = ms(v)?,
                "fifo" => c.fifo = v != "0",
                "loss" => c.loss = num(v)?,
                "ge" => {
                    if f.len() != 2 {
                        return Err("ge=P:R".into());
                    }
                    c.ge = Some((num(f[0])?, num(f[1])?));
                }
                "geloss" => {
                    if f.len() != 2 {
                        return Err("geloss=AVG:BURST".into());
                    }
                    let avg = num(f[0])?;
                    let burst = num(f[1])?.max(1.0);
                    let r = 1.0 / burst;
                    let p = if avg >= 1.0 { 1.0 } else { avg * r / (1.0 - avg) };
                    c.ge = Some((p, r));
                }
                "reorder" => {
                    if f.len() != 2 {
                        return Err("reorder=P:MS".into());
                    }
                    c.reorder = Some((num(f[0])?, ms(f[1])?));
                }
                "dup" => c.dup = num(v)?,
                "outage" => {
                    if f.len() < 2 {
                        return Err("outage=PERIOD_MS:LEN_MS[:hold]".into());
                    }
                    c.outage = OutageSchedule::Periodic {
                        period_us: ms(f[0])?,
                        len_us: ms(f[1])?,
                        phase_us: None,
                    };
                    if f.get(2) == Some(&"hold") {
                        c.outage_mode = OutageMode::Hold;
                    }
                }
                "poutage" => {
                    if f.len() < 3 {
                        return Err("poutage=RATE_HZ:MIN_MS:MAX_MS[:hold]".into());
                    }
                    c.outage = OutageSchedule::Poisson {
                        rate_hz: num(f[0])?,
                        min_us: ms(f[1])?,
                        max_us: ms(f[2])?,
                    };
                    if f.get(3) == Some(&"hold") {
                        c.outage_mode = OutageMode::Hold;
                    }
                }
                "start" => c.start_us = ms(v)?,
                "stop" => c.stop_us = ms(v)?,
                "seed" => c.seed = v.parse().map_err(|_| "bad seed".to_string())?,
                _ => return Err(format!("unknown impairment key '{}'", k)),
            }
        }
        if !(0.0..=1.0).contains(&c.loss) || !(0.0..=1.0).contains(&c.dup) {
            return Err("probabilities must be in [0,1]".into());
        }
        Ok(c)
    }
}

#[derive(Clone, Debug, Default, serde::Serialize)]
pub struct ImpairStats {
    pub submitted: u64,
    pub delivered: u64,
    pub lost_random: u64,
    pub lost_ge: u64,
    pub lost_outage: u64,
    pub held_outage: u64,
    pub duplicated: u64,
    pub reordered: u64,
    pub outages: u64,
}

/// Outage windows generator shared by both directions of a link.
#[derive(Clone, Debug)]
pub struct OutagePlan {
    windows: Vec<(u64, u64)>,
    next_gen: u64,
    sched: OutageSchedule,
    rng: Rng,
    /// no outage starts at or after this (link clock)
    until: u64,
}

impl OutagePlan {
    pub fn new(sched: OutageSchedule, seed: u64) -> Self {
        let mut rng = Rng::derive(seed, 0x07a6e);
        let next_gen = match &sched {
            OutageSchedule::Periodic {
                period_us,
                phase_us,
                ..
            } => phase_us.unwrap_or_else(|| rng.below((*period_us).max(1))),
            OutageSchedule::Poisson { rate_hz, .. } => {
                if *rate_hz > 0.0 {
                    (rng.exp(1.0 / rate_hz) * 1e6) as u64
                } else {
                    u64::MAX
                }
            }
            OutageSchedule::None => u64::MAX,
        };
        OutagePlan {
            windows: Vec::new(),
            next_gen,
            sched,
            rng,
            until: u64::MAX,
        }
    }

    /// No outage starts at or after `t` (link clock; `stop=MS`).
    pub fn stopped(mut self, t: u64) -> Self {
        self.until = t;
        self
    }

    /// [`OutagePlan::delayed`] and [`OutagePlan::stopped`] from a config,
    /// for a link that starts at `t0`.
    pub fn for_link(self, cfg: &ImpairConfig, t0: u64) -> Self {
        let p = self.delayed(t0 + cfg.start_us);
        if cfg.stop_us > 0 {
            p.stopped(t0 + cfg.stop_us)
        } else {
            p
        }
    }

    /// No outage before `t0` (link clock): the schedule starts there
    /// (`start=MS`, U3I-7 reproductions).
    pub fn delayed(mut self, t0: u64) -> Self {
        if self.next_gen != u64::MAX {
            self.next_gen = self.next_gen.saturating_add(t0);
        }
        self
    }

    fn extend_to(&mut self, t: u64) {
        while self.next_gen <= t + 1 {
            if self.next_gen >= self.until {
                self.next_gen = u64::MAX;
                break;
            }
            match self.sched.clone() {
                OutageSchedule::Periodic {
                    period_us, len_us, ..
                } => {
                    let s = self.next_gen;
                    self.windows.push((s, s + len_us));
                    self.next_gen = s + period_us.max(1);
                }
                OutageSchedule::Poisson {
                    rate_hz,
                    min_us,
                    max_us,
                } => {
                    let s = self.next_gen;
                    let len = self.rng.uniform(min_us as f64, max_us as f64) as u64;
                    self.windows.push((s, s + len));
                    self.next_gen = s + len + (self.rng.exp(1.0 / rate_hz) * 1e6) as u64;
                }
                OutageSchedule::None => {
                    self.next_gen = u64::MAX;
                }
            }
            if self.windows.len() > 64 {
                self.windows.drain(0..32);
            }
        }
    }

    /// If `t` is inside an outage, its end time.
    pub fn in_outage(&mut self, t: u64) -> Option<u64> {
        self.extend_to(t);
        self.windows
            .iter()
            .find(|(s, e)| *s <= t && t < *e)
            .map(|(_, e)| *e)
    }

    pub fn count_started_before(&mut self, t: u64) -> usize {
        self.extend_to(t);
        self.windows.iter().filter(|(s, _)| *s <= t).count()
    }
}

/// One direction of an impaired link: packets go in with `submit`, come out
/// with `pop_due` at their delivery time.
pub struct Impairer<T> {
    cfg: ImpairConfig,
    rng: Rng,
    ge_bad: bool,
    last_delivery: u64,
    seq: u64,
    heap: BinaryHeap<Reverse<(u64, u64)>>,
    store: std::collections::HashMap<u64, T>,
    outage: OutagePlan,
    last_outage_seen: Option<u64>,
    pub stats: ImpairStats,
}

impl<T: Clone> Impairer<T> {
    pub fn new(cfg: ImpairConfig) -> Self {
        let outage = OutagePlan::new(cfg.outage.clone(), cfg.seed).for_link(&cfg, 0);
        Self::with_outage(cfg, outage)
    }

    /// Share an outage plan between directions by cloning it.
    pub fn with_outage(cfg: ImpairConfig, outage: OutagePlan) -> Self {
        let rng = Rng::new(cfg.seed);
        Impairer {
            cfg,
            rng,
            ge_bad: false,
            last_delivery: 0,
            seq: 0,
            heap: BinaryHeap::new(),
            store: std::collections::HashMap::new(),
            outage,
            last_outage_seen: None,
            stats: ImpairStats::default(),
        }
    }

    pub fn config(&self) -> &ImpairConfig {
        &self.cfg
    }

    pub fn submit(&mut self, now: u64, pkt: T) {
        self.stats.submitted += 1;
        if self.cfg.is_noop() {
            self.push(now, pkt);
            return;
        }
        // outage
        let mut release_at: Option<u64> = None;
        if let Some(end) = self.outage.in_outage(now) {
            if self.last_outage_seen != Some(end) {
                self.last_outage_seen = Some(end);
                self.stats.outages += 1;
            }
            match self.cfg.outage_mode {
                OutageMode::Drop => {
                    self.stats.lost_outage += 1;
                    return;
                }
                OutageMode::Hold => {
                    self.stats.held_outage += 1;
                    release_at = Some(end);
                }
            }
        }
        // Gilbert-Elliott
        if let Some((p, r)) = self.cfg.ge {
            if self.ge_bad {
                if self.rng.chance(r) {
                    self.ge_bad = false;
                }
            } else if self.rng.chance(p) {
                self.ge_bad = true;
            }
            if self.ge_bad {
                self.stats.lost_ge += 1;
                return;
            }
        }
        if self.rng.chance(self.cfg.loss) {
            self.stats.lost_random += 1;
            return;
        }
        let copies = if self.rng.chance(self.cfg.dup) {
            self.stats.duplicated += 1;
            2
        } else {
            1
        };
        for _ in 0..copies {
            let base = release_at.unwrap_or(now);
            let mut t = base + self.cfg.delay_us;
            if self.cfg.jitter_us > 0 {
                let j = self.rng.uniform(-(self.cfg.jitter_us as f64), self.cfg.jitter_us as f64);
                t = (t as i64 + j as i64).max(base as i64) as u64;
            }
            if self.cfg.jitter_exp_us > 0 {
                t += self.rng.exp(self.cfg.jitter_exp_us as f64) as u64;
            }
            if let Some((p, extra)) = self.cfg.reorder {
                if self.rng.chance(p) {
                    t += extra;
                    self.stats.reordered += 1;
                }
            }
            if self.cfg.fifo {
                t = t.max(self.last_delivery);
                self.last_delivery = t;
            }
            self.push(t, pkt.clone());
        }
    }

    fn push(&mut self, t: u64, pkt: T) {
        self.seq += 1;
        self.store.insert(self.seq, pkt);
        self.heap.push(Reverse((t, self.seq)));
    }

    pub fn next_due(&self) -> Option<u64> {
        self.heap.peek().map(|Reverse((t, _))| *t)
    }

    pub fn pop_due(&mut self, now: u64) -> Vec<T> {
        let mut out = Vec::new();
        while let Some(Reverse((t, s))) = self.heap.peek().copied() {
            if t > now {
                break;
            }
            self.heap.pop();
            if let Some(p) = self.store.remove(&s) {
                out.push(p);
                self.stats.delivered += 1;
            }
        }
        out
    }

    pub fn in_flight(&self) -> usize {
        self.heap.len()
    }
}

/// Both directions of one link with a shared outage plan (a Wi-Fi dropout
/// affects both directions at once).
pub fn link_pair<T: Clone>(up: ImpairConfig, down: ImpairConfig) -> (Impairer<T>, Impairer<T>) {
    let plan = OutagePlan::new(up.outage.clone(), up.seed).for_link(&up, 0);
    let shared = down.outage == up.outage && down.start_us == up.start_us && down.stop_us == up.stop_us;
    let u = Impairer::with_outage(up, plan.clone());
    let d = if shared {
        Impairer::with_outage(down, plan)
    } else {
        Impairer::new(down)
    };
    (u, d)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_forms() {
        let c = ImpairConfig::parse("delay=50,jitter=10,geloss=0.02:4,outage=20000:300").unwrap();
        assert_eq!(c.delay_us, 50_000);
        assert_eq!(c.jitter_us, 10_000);
        let (p, r) = c.ge.unwrap();
        assert!((p / (p + r) - 0.02).abs() < 1e-9);
        assert!((r - 0.25).abs() < 1e-9);
        let c2 = ImpairConfig::parse("delay=5,ge(0.01,0.3),outage(20000,300)").unwrap();
        assert_eq!(c2.ge, Some((0.01, 0.3)));
        assert!(matches!(c2.outage, OutageSchedule::Periodic { period_us: 20_000_000, len_us: 300_000, .. }));
        assert!(ImpairConfig::parse("bogus=1").is_err());
    }

    #[test]
    fn ge_average_loss() {
        let mut c = ImpairConfig::parse("geloss=0.02:4").unwrap();
        c.seed = 5;
        let mut im: Impairer<u32> = Impairer::new(c);
        for i in 0..400_000u64 {
            im.submit(i * 100, i as u32);
        }
        let loss = im.stats.lost_ge as f64 / 400_000.0;
        assert!((loss - 0.02).abs() < 0.003, "loss {}", loss);
    }

    #[test]
    fn outages_start_after_start_ms() {
        let c = ImpairConfig::parse("delay=10,outage=1000:100,start=5000").unwrap();
        assert_eq!(c.start_us, 5_000_000);
        let mut im: Impairer<u64> = Impairer::new(c);
        let mut lost_before = 0;
        for i in 0..10_000u64 {
            let t = i * 1_000;
            let before = im.stats.lost_outage;
            im.submit(t, t);
            if t < 5_000_000 && im.stats.lost_outage > before {
                lost_before += 1;
            }
            im.pop_due(t);
        }
        assert_eq!(lost_before, 0, "no outage before start");
        // 5 s of outages after the start: ~500 dropped
        assert!((im.stats.lost_outage as i64 - 500).abs() <= 110, "{}", im.stats.lost_outage);
    }

    #[test]
    fn outages_stop_at_stop_ms() {
        let c = ImpairConfig::parse("delay=10,outage=1000:100,start=2000,stop=5000").unwrap();
        assert_eq!((c.start_us, c.stop_us), (2_000_000, 5_000_000));
        let mut im: Impairer<u64> = Impairer::new(c);
        let (mut before, mut after) = (0, 0);
        for i in 0..10_000u64 {
            let t = i * 1_000;
            let b = im.stats.lost_outage;
            im.submit(t, t);
            if im.stats.lost_outage > b {
                if t < 2_000_000 {
                    before += 1;
                }
                if t >= 5_100_000 {
                    after += 1;
                }
            }
            im.pop_due(t);
        }
        assert_eq!((before, after), (0, 0), "outages only between start and stop");
        assert!((im.stats.lost_outage as i64 - 300).abs() <= 110, "{}", im.stats.lost_outage);
    }

    #[test]
    fn delay_and_outage() {
        let c = ImpairConfig::parse("delay=10,outage=1000:100").unwrap();
        let mut im: Impairer<u64> = Impairer::new(c);
        let mut delivered = 0;
        for i in 0..10_000u64 {
            let t = i * 1_000; // 1 ms spacing, 10 s
            im.submit(t, t);
            for p in im.pop_due(t) {
                assert_eq!(t - p, 10_000);
                delivered += 1;
            }
        }
        // 10 outages of 100 ms each -> ~1000 dropped
        assert!((im.stats.lost_outage as i64 - 1000).abs() <= 10, "{}", im.stats.lost_outage);
        assert!(delivered > 8900);
    }
}
