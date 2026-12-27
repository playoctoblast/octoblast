//! Log-linear histogram (8 us resolution below 1 ms, 64 sub-buckets per
//! power of two above) for latency/RTT/stall statistics.

#[derive(Clone, Debug)]
pub struct Hist {
    counts: Vec<u64>,
    n: u64,
    sum: u128,
    min: u64,
    max: u64,
}

const LIN: u64 = 1024;
const LIN_RES: u64 = 8;
const SUB: u64 = 64;

fn idx(v: u64) -> usize {
    if v < LIN {
        (v / LIN_RES) as usize
    } else {
        let e = 63 - v.leading_zeros() as u64; // >= 10
        let sub = (v >> (e - 6)) & (SUB - 1);
        ((LIN / LIN_RES) + (e - 10) * SUB + sub) as usize
    }
}

fn upper(i: usize) -> u64 {
    let i = i as u64;
    let lin_n = LIN / LIN_RES;
    if i < lin_n {
        (i + 1) * LIN_RES - 1
    } else {
        let k = i - lin_n;
        let e = 10 + k / SUB;
        let sub = k % SUB;
        let base = (1u64 << e) + (sub << (e - 6));
        base + (1u64 << (e - 6)) - 1
    }
}

impl Default for Hist {
    fn default() -> Self {
        Self::new()
    }
}

impl Hist {
    pub fn new() -> Self {
        Hist {
            counts: vec![0; (LIN / LIN_RES + 54 * SUB) as usize],
            n: 0,
            sum: 0,
            min: u64::MAX,
            max: 0,
        }
    }

    pub fn add(&mut self, v: u64) {
        let i = idx(v).min(self.counts.len() - 1);
        self.counts[i] += 1;
        self.n += 1;
        self.sum += v as u128;
        self.min = self.min.min(v);
        self.max = self.max.max(v);
    }

    pub fn merge(&mut self, o: &Hist) {
        for (a, b) in self.counts.iter_mut().zip(o.counts.iter()) {
            *a += b;
        }
        self.n += o.n;
        self.sum += o.sum;
        self.min = self.min.min(o.min);
        self.max = self.max.max(o.max);
    }

    pub fn count(&self) -> u64 {
        self.n
    }

    pub fn max(&self) -> u64 {
        self.max
    }

    pub fn mean(&self) -> f64 {
        if self.n == 0 {
            0.0
        } else {
            self.sum as f64 / self.n as f64
        }
    }

    /// Upper bound of the bucket holding quantile q (conservative).
    pub fn quantile(&self, q: f64) -> u64 {
        if self.n == 0 {
            return 0;
        }
        let target = ((q * self.n as f64).ceil() as u64).clamp(1, self.n);
        let mut acc = 0;
        for (i, c) in self.counts.iter().enumerate() {
            acc += c;
            if acc >= target {
                return upper(i).min(self.max);
            }
        }
        self.max
    }

    pub fn summary(&self) -> HistSummary {
        HistSummary {
            count: self.n,
            min: if self.n == 0 { 0 } else { self.min },
            mean: self.mean(),
            p50: self.quantile(0.50),
            p90: self.quantile(0.90),
            p99: self.quantile(0.99),
            p999: self.quantile(0.999),
            max: self.max,
        }
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize, PartialEq)]
pub struct HistSummary {
    pub count: u64,
    pub min: u64,
    pub mean: f64,
    pub p50: u64,
    pub p90: u64,
    pub p99: u64,
    pub p999: u64,
    pub max: u64,
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn quantiles() {
        let mut h = Hist::new();
        for v in 0..10_000u64 {
            h.add(v);
        }
        let p50 = h.quantile(0.5);
        assert!((4900..=5100).contains(&p50), "{}", p50);
        let p99 = h.quantile(0.99);
        assert!((9800..=10100).contains(&p99), "{}", p99);
        assert_eq!(h.quantile(1.0), 9999);
        for i in 0..2000 {
            assert!(upper(i) >= upper(i.saturating_sub(1)));
        }
        for v in [0u64, 7, 8, 1023, 1024, 5000, 1 << 20, 1 << 40] {
            assert!(upper(idx(v)) >= v, "v={}", v);
        }
    }
}
