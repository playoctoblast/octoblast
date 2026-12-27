//! RTT estimation from t_tx / t_echo / t_held (RFC 6298 smoothing).

use crate::stats::Hist;

#[derive(Clone, Debug)]
pub struct RttEstimator {
    /// All accepted samples (us), for reporting.
    pub hist: Hist,
    srtt: f64,
    rttvar: f64,
    min: u64,
    latest: u64,
    samples: u64,
    initial: u64,
}

impl RttEstimator {
    pub fn new(initial_us: u64) -> Self {
        RttEstimator {
            hist: Hist::new(),
            srtt: initial_us as f64,
            rttvar: initial_us as f64 / 2.0,
            min: u64::MAX,
            latest: 0,
            samples: 0,
            initial: initial_us,
        }
    }

    pub fn on_sample(&mut self, s: u64) {
        let sf = s as f64;
        if self.samples == 0 {
            self.srtt = sf;
            self.rttvar = sf / 2.0;
        } else {
            self.rttvar = 0.75 * self.rttvar + 0.25 * (self.srtt - sf).abs();
            self.srtt = 0.875 * self.srtt + 0.125 * sf;
        }
        self.samples += 1;
        self.hist.add(s);
        self.latest = s;
        if s < self.min {
            self.min = s;
        }
    }

    pub fn has_samples(&self) -> bool {
        self.samples > 0
    }
    pub fn srtt_us(&self) -> u64 {
        self.srtt as u64
    }
    pub fn rttvar_us(&self) -> u64 {
        self.rttvar as u64
    }
    pub fn min_us(&self) -> u64 {
        if self.min == u64::MAX {
            self.initial
        } else {
            self.min
        }
    }
    pub fn latest_us(&self) -> u64 {
        self.latest
    }
    pub fn samples(&self) -> u64 {
        self.samples
    }
}
