//! SEY-5: a deterministic in-memory network of probe stations (the members:
//! lobby, association, DataSharing, K1 / host statue) plus synthetic
//! spectators ([`crate::spect_client`]) on one dedicated relay, and the
//! byte-driven spectator fuzz program on top of it.
//!
//! The members' traffic is recorded per station as a hash of every
//! datagram the relay sent it ([`SpectNet::member_streams`]), so a test
//! can compare the players' streams with 0 and with 8 spectators, or with
//! and without a fuzzed spectator, byte for byte. Fixed 1 ms steps and a
//! fixed one-way delay keep the schedule identical whatever spectators do.

use std::collections::VecDeque;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use crate::probe::{evaluate, ProbeConfig, ProbeReport, Station};
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::relay::{Relay, RelayConfig};
use crate::spect_client::{SpectClient, SpectClientConfig};
use crate::spect_wire::*;

pub const MEMBER_SECRET: &[u8] = b"sey5 spectnet member secret";
pub const SPECT_SECRET: &[u8] = b"sey5 spectnet spectator secret";
/// The probe stations' build hash (`probe::Station`), used as the room's watch8.
pub const PROBE_WATCH8: [u8; 8] = *b"M1PROBE\0";

pub fn member_addr(slot: u8) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 5, 0, slot + 1)), 41000)
}

pub fn spect_addr(i: usize, gen: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 6, 0, i as u8 + 1)), 42000 + gen)
}

fn fnv(b: &[u8]) -> u64 {
    let mut h = 0xcbf2_9ce4_8422_2325u64;
    for x in b {
        h ^= *x as u64;
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    h
}

pub struct SpectNet {
    pub relay: Relay,
    pub stations: Vec<Station>,
    pub specs: Vec<Option<SpectClient>>,
    pub spec_addrs: Vec<SocketAddr>,
    /// spectator i receives nothing while set
    pub spec_blocked: Vec<bool>,
    pub now: u64,
    pub room: u32,
    pub cfg: ProbeConfig,
    pub delay_us: u64,
    up: VecDeque<(u64, SocketAddr, Vec<u8>)>,
    down: VecDeque<(u64, usize, Vec<u8>)>,
    spec_down: VecDeque<(u64, usize, Vec<u8>)>,
    /// per station: hashes of every datagram the relay sent it, in order
    member_tx: Vec<Vec<u64>>,
    member_tx_bytes: u64,
}

impl SpectNet {
    /// `watch`: make the room watchable (`set_spect`) when the relay has
    /// spectate on.
    pub fn new(cfg: &ProbeConfig, rc: RelayConfig, watch: bool) -> Self {
        let now = 1_000_000;
        let hostmig = rc.host_statue;
        let mut relay = Relay::new_seeded(rc, cfg.seed ^ 0x5E5);
        relay.spect_seed(cfg.seed);
        let members: Vec<(Ticket, u8, u8)> = (0..cfg.stations as u8)
            .map(|s| (Ticket::dev(MEMBER_SECRET, "SPN", s), s, if s == 0 { 0 } else { 1 }))
            .collect();
        let room = relay.open_room_hostmig(now, "SPN", &members, 600_000_000, true, hostmig);
        if watch {
            relay.set_spect(room, PROBE_WATCH8, host_engine::JIT_A64);
        }
        let stations = (0..cfg.stations as u8)
            .map(|s| {
                let sid = 0x2000_0000_0000_0000u64 | ((cfg.seed & 0xFFFF) << 16) | (s as u64 + 1);
                Station::new(cfg, s, Ticket::dev(MEMBER_SECRET, "SPN", s), sid, 1_700_000_000_000 + s as u64, now)
            })
            .collect();
        SpectNet {
            relay,
            stations,
            specs: Vec::new(),
            spec_addrs: Vec::new(),
            spec_blocked: Vec::new(),
            now,
            room,
            cfg: cfg.clone(),
            delay_us: 5_000,
            up: VecDeque::new(),
            down: VecDeque::new(),
            spec_down: VecDeque::new(),
            member_tx: vec![Vec::new(); cfg.stations],
            member_tx_bytes: 0,
        }
    }

    pub fn spect_ticket(i: u8) -> Ticket {
        Ticket::dev(SPECT_SECRET, "SPN-SPECT", i)
    }

    /// A spectator with index `i` (0..7 per room; `i` also picks its ticket
    /// and address): its ticket goes to the relay now, it starts HELLO. Its
    /// HELLO time is the wall clock (SEY-7 / K11: the dedicated relay refuses a
    /// HELLO more than 15 min ahead of it; the fuzz HELLOs below are a minute
    /// ahead and so newer).
    pub fn add_spectator(&mut self, i: u8, req: SpecReq) -> bool {
        let t = Self::spect_ticket(i);
        let ok = self.relay.add_spectator(self.now, self.room, i % 8, t.clone());
        let mut c = SpectClientConfig::new(t, 0x7000_0000 + i as u64 * 17 + 1, crate::util::unix_ms() + i as u64, PROBE_WATCH8, [0; 20]);
        c.req = req;
        let idx = i as usize;
        while self.specs.len() <= idx {
            self.specs.push(None);
            self.spec_addrs.push(spect_addr(self.spec_addrs.len(), 0));
            self.spec_blocked.push(false);
        }
        self.specs[idx] = Some(SpectClient::new(c));
        ok
    }

    pub fn from_start() -> SpecReq {
        SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: 0, resume_n: 0 }
    }

    pub fn spec(&mut self, i: usize) -> &mut SpectClient {
        self.specs[i].as_mut().unwrap()
    }

    /// Inject a datagram from a spectator's address (fuzz).
    pub fn inject(&mut self, src: SocketAddr, d: Vec<u8>) {
        self.up.push_back((self.now + self.delay_us, src, d));
    }

    fn step(&mut self) {
        let now = self.now;
        // K1 / host statue: the station in kill_slot goes dead (netprobe's rule)
        if let Some(k) = self.cfg.kill_slot {
            if now >= self.start_us() + (self.cfg.kill_secs * 1e6) as u64 {
                if let Some(s) = self.stations.get_mut(k as usize) {
                    s.killed = true;
                }
            }
        }
        for i in 0..self.stations.len() {
            if self.stations[i].killed {
                continue;
            }
            for d in self.stations[i].tick(now) {
                self.up.push_back((now + self.delay_us, member_addr(i as u8), d));
            }
        }
        for i in 0..self.specs.len() {
            if let Some(c) = self.specs[i].as_mut() {
                for d in c.poll(now) {
                    self.up.push_back((now + self.delay_us, self.spec_addrs[i], d));
                }
            }
        }
        while self.up.front().map_or(false, |x| x.0 <= now) {
            let (_, a, d) = self.up.pop_front().unwrap();
            let dead = (0..self.stations.len()).any(|i| self.stations[i].killed && member_addr(i as u8) == a);
            if !dead {
                self.relay.on_datagram(now, a, &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = (0..self.stations.len()).find(|i| member_addr(*i as u8) == o.dst) {
                self.member_tx[i].push(fnv(&o.bytes));
                self.member_tx_bytes += o.bytes.len() as u64;
                self.down.push_back((now + self.delay_us, i, o.bytes));
            } else if let Some(i) = self.spec_addrs.iter().position(|a| *a == o.dst) {
                if !self.spec_blocked[i] {
                    self.spec_down.push_back((now + self.delay_us, i, o.bytes));
                }
            }
        }
        while self.down.front().map_or(false, |x| x.0 <= now) {
            let (_, i, d) = self.down.pop_front().unwrap();
            if !self.stations[i].killed {
                self.stations[i].on_datagram(now, &d);
            }
        }
        while self.spec_down.front().map_or(false, |x| x.0 <= now) {
            let (_, i, d) = self.spec_down.pop_front().unwrap();
            if let Some(c) = self.specs[i].as_mut() {
                c.on_datagram(now, &d);
            }
        }
    }

    /// Advance to `t_end` (absolute) in 1 ms steps.
    pub fn run_until(&mut self, t_end: u64) {
        while self.now < t_end {
            self.step();
            self.now += 1_000;
        }
    }

    pub fn run_secs(&mut self, secs: f64) {
        let t = self.now + (secs * 1e6) as u64;
        self.run_until(t);
    }

    pub fn start_us(&self) -> u64 {
        1_000_000
    }

    pub fn evaluate(&mut self) -> ProbeReport {
        let newest = self.relay.ds_state(self.room).and_then(|x| x.0);
        evaluate(&mut self.stations, newest)
    }

    /// Per station: (datagrams, hashes) the relay sent it.
    pub fn member_streams(&self) -> &[Vec<u64>] {
        &self.member_tx
    }

    pub fn member_tx_bytes(&self) -> u64 {
        self.member_tx_bytes
    }

    // ------------------------------------------------------------ fuzz

    /// Interpret `data` as spectator-side operations against a running
    /// room (`n` spectators already added). Members are driven as usual;
    /// what spectators do must never change their streams.
    pub fn fuzz(&mut self, data: &[u8]) {
        let mut i = 0usize;
        let take = |i: &mut usize, n: usize| -> Vec<u8> {
            let s = (*i).min(data.len());
            let e = (s + n).min(data.len());
            *i = e;
            data[s..e].to_vec()
        };
        let mut steps = 0;
        while i < data.len() && steps < 128 {
            steps += 1;
            let op = data[i];
            i += 1;
            let who = take(&mut i, 1).first().copied().unwrap_or(0) as usize % self.specs.len().max(1);
            match op % 8 {
                0 => {
                    // arbitrary record bytes, correctly tagged on the spectator's session
                    let n = take(&mut i, 1).first().copied().unwrap_or(0) as usize * 4;
                    let b = take(&mut i, n);
                    if let Some(c) = self.specs.get_mut(who).and_then(|c| c.as_mut()) {
                        let d = c.link_mut().build_raw(self.now, &b);
                        let a = self.spec_addrs[who];
                        self.inject(a, d);
                    }
                }
                1 => {
                    // a structured request (any flags / codecs / resume)
                    let b = take(&mut i, 10);
                    let q = SpecReq {
                        flags: b.first().copied().unwrap_or(1),
                        codecs: b.get(1).copied().unwrap_or(1),
                        resume_epoch: b.get(2).copied().unwrap_or(0) as u32,
                        resume_n: u32::from_le_bytes([b.get(3).copied().unwrap_or(0), b.get(4).copied().unwrap_or(0), 0, 0]),
                    };
                    if let Some(c) = self.specs.get_mut(who).and_then(|c| c.as_mut()) {
                        let _ = c.link_mut().queue_r_raw(srt::SPEC_REQ, &SpectRecord::Req(q).encode_body(), 0, 0);
                    }
                }
                2 => {
                    // a spectator HELLO with arbitrary fields after the header
                    let b = take(&mut i, 48);
                    let t = Self::spect_ticket(who as u8);
                    let sid = 0x9000_0000 + who as u64;
                    let keys = t.session_keys(sid);
                    let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1 + steps as u32, r_ack: 0, r_sack: 0, t_tx: 0, t_echo: 0, t_held: 0 };
                    let mut w8 = PROBE_WATCH8;
                    for (k, x) in b.iter().take(8).enumerate() {
                        w8[k] ^= *x;
                    }
                    let hello = SpectHello { proto: 2 + (b.get(8).copied().unwrap_or(0) & 1) as u16, ticket_id: t.id, watch8: w8, rom_sha1: [0; 20], client_time_ms: crate::util::unix_ms() + 60_000 + (steps as u64).min(800_000) };
                    let mut d = hello_datagram(&h, &hello, &keys.c2s);
                    if let Some(&x) = b.get(9) {
                        // sometimes break a field after tagging (bad tag / bad flags)
                        if x & 0x80 != 0 {
                            let p = HEADER_LEN + (x as usize % (HELLO_LEN - HEADER_LEN));
                            d[p] ^= 1;
                        }
                    }
                    self.inject(spect_addr(who, 7), d);
                }
                3 => {
                    // time passes
                    let dt = take(&mut i, 1).first().copied().unwrap_or(0) as u64;
                    let t = self.now + dt * 2_000 + 1_000;
                    self.run_until(t);
                }
                4 => {
                    // a spectator stops receiving, or receives again
                    if let Some(b) = self.spec_blocked.get_mut(who) {
                        *b = !*b;
                    }
                }
                5 => {
                    // NAT rebinding of a spectator
                    let g = take(&mut i, 1).first().copied().unwrap_or(0) as u16;
                    if who < self.spec_addrs.len() {
                        self.spec_addrs[who] = spect_addr(who, 1 + g);
                    }
                }
                6 => {
                    // unauthenticated bytes on a spectator's session id
                    let n = take(&mut i, 1).first().copied().unwrap_or(0) as usize * 4;
                    let mut b = take(&mut i, n);
                    if b.len() >= HEADER_LEN + TAG_LEN {
                        b[..2].copy_from_slice(&MAGIC.to_le_bytes());
                        b[2] = VERSION;
                        b[3] = KIND_DATA;
                        b[4..12].copy_from_slice(&(0x7000_0000u64 + who as u64 * 17 + 1).to_le_bytes());
                    }
                    self.inject(spect_addr(who, 9), b);
                }
                _ => {
                    // a spectator leaves (BYE) or a new ticket replaces it
                    if let Some(c) = self.specs.get_mut(who).and_then(|c| c.as_mut()) {
                        if op & 0x10 != 0 {
                            let ds = c.leave(self.now);
                            let a = self.spec_addrs[who];
                            for d in ds {
                                self.inject(a, d);
                            }
                        } else {
                            let _ = self.add_spectator(who as u8, Self::from_start());
                        }
                    }
                }
            }
            self.run_until(self.now + 1_000);
        }
        // bounds that hold whatever spectators did
        assert!(self.relay.spect_session_count() <= SPECT_PER_SERVER);
        assert!(self.relay.spect_store_bytes(None) <= STORE_RELAY_MAX + MAX_DATAGRAM * 64);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spectnet_binds_a_spectator_and_streams() {
        let cfg = ProbeConfig { stations: 3, lobby_secs: 1.0, run_secs: 6.0, seed: 3, ..Default::default() };
        let mut rc = RelayConfig::dedicated();
        rc.spectate = true;
        let mut net = SpectNet::new(&cfg, rc, true);
        assert!(net.add_spectator(0, SpectNet::from_start()));
        net.run_secs(5.0);
        let c = net.spec(0);
        assert!(c.welcome.is_some(), "state {:?}", c.state);
        assert!(c.errors.is_empty(), "{:?}", c.errors);
        assert_eq!(c.sessions.len(), 1, "one DataSharing session streamed");
        assert!(c.sessions[0].sets_records > 0);
    }
}
