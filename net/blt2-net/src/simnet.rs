//! In-memory, deterministic network: one [`Relay`], N probe [`Station`]s,
//! an [`Impairer`] per link direction and a virtual microsecond clock.
//! Used by tests (and `netprobe --sim`) to run long impaired scenarios in
//! seconds with exactly reproducible results.

use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use crate::impair::{ImpairConfig, Impairer, OutagePlan};
use crate::probe::{evaluate, ProbeConfig, ProbeReport, Station};
use crate::proto::crypto::Ticket;
use crate::relay::{Relay, RelayConfig};

pub const DEV_SECRET: &[u8] = b"blt2-net simnet dev secret";

pub struct SimNet {
    pub relay: Relay,
    pub stations: Vec<Station>,
    pub up: Vec<Impairer<Vec<u8>>>,
    pub down: Vec<Impairer<Vec<u8>>>,
    pub addrs: Vec<SocketAddr>,
    pub now: u64,
    pub room: u32,
    pub cfg: ProbeConfig,
    /// Datagrams injected by tests (attacks) are delivered as-is.
    pub injected: Vec<(u64, SocketAddr, Vec<u8>)>,
    pub delivered_to_stations: u64,
}

pub fn station_addr(slot: u8, gen: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 0, 0, slot + 1)), 40000 + gen)
}

impl SimNet {
    pub fn new(cfg: &ProbeConfig, relay_cfg: RelayConfig, up: &ImpairConfig, down: &ImpairConfig) -> Self {
        let now = 1_000_000;
        let mut relay = Relay::new_seeded(relay_cfg, cfg.seed ^ 0xBEEF);
        let mut members = Vec::new();
        for slot in 0..cfg.stations as u8 {
            let role = if slot == 0 { 0 } else { 1 };
            members.push((Ticket::dev(DEV_SECRET, "SIM", slot), slot, role));
        }
        let room = relay.open_room(now, "SIM", &members, 600_000_000, true);
        let mut stations = Vec::new();
        let mut ups = Vec::new();
        let mut downs = Vec::new();
        let mut addrs = Vec::new();
        for slot in 0..cfg.stations as u8 {
            let t = Ticket::dev(DEV_SECRET, "SIM", slot);
            let sid = 0x1000_0000_0000_0000u64 | ((cfg.seed & 0xFFFF) << 16) | slot as u64 + 1;
            stations.push(Station::new(cfg, slot, t, sid, 1_700_000_000_000 + slot as u64, now));
            let mut u = up.clone();
            u.seed = up.seed.wrapping_mul(31).wrapping_add(slot as u64 * 2 + 1);
            let mut d = down.clone();
            d.seed = down.seed.wrapping_mul(37).wrapping_add(slot as u64 * 2 + 2);
            // one outage plan per link, shared by both directions
            let plan = OutagePlan::new(u.outage.clone(), u.seed ^ (slot as u64 * 977)).for_link(&u, now);
            ups.push(Impairer::with_outage(u, plan.clone()));
            if d.outage == up.outage {
                downs.push(Impairer::with_outage(d, plan));
            } else {
                downs.push(Impairer::new(d));
            }
            addrs.push(station_addr(slot, 0));
        }
        SimNet {
            relay,
            stations,
            up: ups,
            down: downs,
            addrs,
            now,
            room,
            cfg: cfg.clone(),
            injected: Vec::new(),
            delivered_to_stations: 0,
        }
    }

    /// Simulate NAT rebinding: the station's source address changes.
    pub fn rebind(&mut self, slot: usize, gen: u16) {
        self.addrs[slot] = station_addr(slot as u8, gen);
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.stations.len() {
            for d in self.stations[i].tick(now) {
                self.up[i].submit(now, d);
            }
        }
        let inj: Vec<(u64, SocketAddr, Vec<u8>)> = {
            let (due, keep): (Vec<_>, Vec<_>) = self.injected.drain(..).partition(|x| x.0 <= now);
            self.injected = keep;
            due
        };
        for (_, a, d) in inj {
            self.relay.on_datagram(now, a, &d);
        }
        for i in 0..self.stations.len() {
            for d in self.up[i].pop_due(now) {
                self.relay.on_datagram(now, self.addrs[i], &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if o.origin_us != 0 {
                self.relay.record_latency(now.saturating_sub(o.origin_us));
            }
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
                self.down[i].submit(now, o.bytes);
            }
        }
        for i in 0..self.stations.len() {
            for d in self.down[i].pop_due(now) {
                self.delivered_to_stations += 1;
                self.stations[i].on_datagram(now, &d);
            }
        }
    }

    fn next_event(&self) -> u64 {
        let mut t = self.relay.next_wakeup(self.now);
        for (i, s) in self.stations.iter().enumerate() {
            t = t.min(s.next_wakeup(self.now));
            if let Some(x) = self.up[i].next_due() {
                t = t.min(x);
            }
            if let Some(x) = self.down[i].next_due() {
                t = t.min(x);
            }
        }
        for x in &self.injected {
            t = t.min(x.0);
        }
        t.max(self.now + 1)
    }

    /// Advance virtual time to `t_end` (absolute, us).
    pub fn run_until(&mut self, t_end: u64) {
        while self.now < t_end {
            self.step();
            self.now = self.next_event().min(t_end);
        }
        self.step();
    }

    pub fn run_secs(&mut self, secs: f64) {
        let t = self.now + (secs * 1e6) as u64;
        self.run_until(t);
    }

    pub fn start_us(&self) -> u64 {
        1_000_000
    }

    /// Run the whole probe (run_secs + drain) and evaluate.
    pub fn run_probe(&mut self, drain_secs: f64) -> ProbeReport {
        let end = self.start_us() + ((self.cfg.run_secs + drain_secs) * 1e6) as u64;
        self.run_until(end);
        let newest = self.relay.ds_state(self.room).and_then(|x| x.0);
        evaluate(&mut self.stations, newest)
    }
}
