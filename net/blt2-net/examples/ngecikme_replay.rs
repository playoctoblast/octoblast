//! N-GECIKME (3.7): replay a room's links, as a live server measured them, through the REAL relay (`Relay`, `Client`: the
//! same code as `blt2-server`) on a virtual clock, for one key delay L after another. Nothing here is used by the relay or the
//! app; no socket is opened, no time is measured: a run gives the same numbers on a busy machine.
//!
//! **Links** (`--trace FILE`, written by `tools/ngecikme_an.py --traces`; never in git): per player and 10-s window the round
//! trip's p50 / p95 / max of the server's `tick_member` rows. Each window is cut into slots of `--burst-ms` (120); every slot
//! draws one quantile `u` and adds `Q(u) - p50` to one direction (piecewise linear through p50, p95 and max), so a
//! slot is a Wi-Fi hold: in order, given back in one burst at its end. `--profile m4|m8|lan` is a synthetic room instead.
//!
//! **Station** (the app's pacing, `app20/session/net_late.h` and `net_pace_frame`): one try per DS frame; a set that has not
//! arrived costs the whole frame; the catch-up (debt and lag rules, cushion up to 2, factor `--factor`) runs early frames.
//! Clock errors of +-60 ppm. Not modelled: the audio trim, layer C's starve nudge, the emulator's own slow frames.
//!
//! **Game**: a round every `--round` sets: 38 frames without a set (the game's peer wait), then the battle, then
//! `--busy` (0.2) of the round with the message bit in every record (menus and results: late fill refuses those sets).
//!
//! ```text
//! cargo run --offline --release --example ngecikme_replay -- --trace T.json --l 2,3,4,5,6 [--secs 300] [--seeds 3] [--json]
//!     [--stations a,b,..] [--margin-ms -5] [--rtt-k 2] [--stale 60] [--late-fill on|off] [--events DIR]
//!     [--hitch S:MS] [--edge on|off] [--slip P] [--late-start FRAMES] [--idle on|off] [--auto "ceiling=5,first=1,steady=12,normal=off"] [--games 2]
//! ```
//! N-KENAR: `--edge off` = the station without net_late.h's edge rule; `--slip P`: at every start of a round and every 110 sets of the
//! message part a station that is not the host takes one frame more with probability P (the game's own screens; no stall is counted); `--late-start N`: every station
//! but the host begins its session N frames late (real apps: ~26); `--idle on`: nobody presses a key.
//! `--pll off`: a station's frames drift by its own clock error instead of being locked to the host's (net_pace_frame's child phase lock).
//! `--auto`: the relay picks L itself (the real `choose_l`) in `--games` games of one lobby room.

use std::collections::{BTreeMap, VecDeque};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig, RelayEvent};
use blt2_net::replaysim::deadline::synth_keys;
use blt2_net::rng::{hash64, Rng};
use blt2_net::util::Args;

const SECRET: &[u8] = b"ngecikme replay";
const F_US: f64 = 1e6 / blt2_net::DS_FRAME_HZ;
const HOLD_FRAMES: u32 = 38;

// ------------------------------------------------------------------ links

#[derive(Clone, Debug)]
struct Win {
    p50: f64,
    p95: f64,
    max: f64,
}

#[derive(Clone, Debug, Default)]
struct Room {
    names: Vec<String>,
    wins: Vec<Vec<Win>>,
}

/// One direction: base + small jitter + the slot's extra, in order.
struct Dir {
    base_us: f64,
    jit_us: f64,
    /// extra (us) per slot of this direction
    extra: Vec<(f64, f64)>,
    slot_us: f64,
    last: u64,
    rng: Rng,
    q: VecDeque<(u64, Vec<u8>)>,
}

impl Dir {
    fn submit(&mut self, now: u64, d: Vec<u8>) {
        let k = ((now as f64 / self.slot_us) as usize) % self.extra.len();
        let (base, extra) = self.extra[k];
        let t = now as f64 + self.base_us + base + extra + self.rng.exp(self.jit_us);
        let t = (t as u64).max(self.last);
        self.last = t;
        self.q.push_back((t, d));
    }
    fn due(&mut self, now: u64) -> Option<Vec<u8>> {
        if self.q.front().map_or(false, |x| x.0 <= now) {
            self.q.pop_front().map(|x| x.1)
        } else {
            None
        }
    }
}

/// The two directions of one player's link over `secs` (the windows repeat).
fn link(w: &[Win], seed: u64, secs: f64, slot_ms: f64) -> (Dir, Dir) {
    let mut rng = Rng::derive(seed, 0xD1);
    let jit = 250.0;
    let n = (secs * 1000.0 / slot_ms) as usize + 2;
    let start = rng.below(w.len() as u64) as usize;
    let (mut up, mut down) = (Vec::with_capacity(n), Vec::with_capacity(n));
    for k in 0..n {
        let x = &w[(start + (k as f64 * slot_ms / 10_000.0) as usize) % w.len()];
        let u = rng.f64();
        let q = if u < 0.5 {
            0.0
        } else if u < 0.95 {
            (x.p95 - x.p50).max(0.0) * (u - 0.5) / 0.45
        } else {
            (x.p95 - x.p50).max(0.0) + (x.max - x.p95).max(0.0) * (u - 0.95) / 0.05
        };
        let base = ((x.p50 * 1000.0 - 4.0 * jit) / 2.0).max(100.0);
        let on_up = rng.chance(0.5);
        up.push((base, if on_up { q * 1000.0 } else { 0.0 }));
        down.push((base, if on_up { 0.0 } else { q * 1000.0 }));
    }
    let mk = |extra: Vec<(f64, f64)>, s: u64| Dir {
        base_us: 0.0,
        jit_us: jit,
        extra,
        slot_us: slot_ms * 1000.0,
        last: 0,
        rng: Rng::derive(seed, s),
        q: VecDeque::new(),
    };
    (mk(up, 0xD2), mk(down, 0xD3))
}

fn synthetic(name: &str) -> Room {
    // the steady players and the spiky one of the live rooms, rounded (docs/v37/N-GECIKME.md)
    let st = |p50: f64| Win { p50, p95: p50 + 3.0, max: p50 + 12.0 };
    let spiky = Win { p50: 54.0, p95: 84.0, max: 190.0 };
    let w: Vec<Win> = match name {
        "lan" => vec![st(4.0), st(5.0), st(6.0), st(4.0)],
        // a home Wi-Fi LAN: no spiky player, everybody a little uneven
        "lanwifi" => (0..4).map(|i| Win { p50: 6.0 + i as f64, p95: 18.0 + 2.0 * i as f64, max: 60.0 }).collect(),
        "near2" => vec![st(21.0), st(28.0)],
        "near4" => vec![st(21.0), st(27.0), st(24.0), st(22.0)],
        // N-KENAR: one player whose round trip is longer than L (A, the far one)
        "late4" => vec![st(21.0), st(24.0), st(22.0), st(95.0)],
        "near8" => (0..8).map(|i| st(20.0 + i as f64)).collect(),
        "far4" => vec![st(21.0), st(41.0), st(45.0), st(40.0)],
        "far8" => (0..8).map(|i| st([21.0, 41.0, 44.0, 41.0, 45.0, 40.0, 42.0, 23.0][i])).collect(),
        // steady but uneven: tails of 15-25 ms, no spiky player
        "uneven4" => vec![st(21.0), Win { p50: 28.0, p95: 38.0, max: 60.0 }, Win { p50: 24.0, p95: 40.0, max: 70.0 }, st(22.0)],
        "uneven8" => (0..8).map(|i| if i % 2 == 1 { Win { p50: 28.0, p95: 40.0, max: 65.0 } } else { st(22.0 + i as f64) }).collect(),
        "m8" => vec![st(21.0), st(41.0), st(44.0), st(41.0), st(45.0), st(24.0), st(22.0), spiky],
        "m8near" => vec![st(21.0), st(20.0), st(27.0), st(22.0), st(24.0), st(29.0), st(21.0), spiky],
        _ => vec![st(21.0), st(20.0), st(26.0), spiky],
    };
    let n = w.len();
    Room { names: (0..n).map(|i| if i + 1 == n && ["m4", "m8", "m8near", "late4"].contains(&name) { "A".into() } else { ((b'B' + i as u8) as char).to_string() }).collect(), wins: w.into_iter().map(|x| vec![x]).collect() }
}

fn load(path: &str) -> Room {
    let v: serde_json::Value = serde_json::from_str(&std::fs::read_to_string(path).expect("trace")).expect("json");
    let mut r = Room::default();
    for p in v["players"].as_array().expect("players") {
        r.names.push(p["letter"].as_str().unwrap_or("?").to_string());
        r.wins.push(
            p["windows"]
                .as_array()
                .expect("windows")
                .iter()
                .map(|w| Win { p50: w[0].as_f64().unwrap(), p95: w[1].as_f64().unwrap(), max: w[2].as_f64().unwrap() })
                .collect(),
        );
    }
    r
}

// ------------------------------------------------------------------ station

/// `app20/session/net_late.h` Cushion (level 0..2).
#[derive(Default)]
struct Cushion {
    ring: VecDeque<f64>,
    level: i64,
    calm: Option<f64>,
    j: f64,
}

impl Cushion {
    fn arrival(&mut self, t_ms: f64, i: u64) {
        self.ring.push_back(t_ms - i as f64 * F_US / 1000.0);
        if self.ring.len() > 60 {
            self.ring.pop_front();
        }
    }
    fn spread(v: &[f64]) -> f64 {
        let mut v = v.to_vec();
        v.sort_by(|a, b| a.partial_cmp(b).unwrap());
        let lo = v.len() / 4;
        v[v.len() - 1 - lo] - v[lo]
    }
    fn update(&mut self, now_s: f64) {
        let r: Vec<f64> = self.ring.iter().copied().collect();
        let j = if r.len() < 30 {
            0.0
        } else if r.len() < 60 {
            Self::spread(&r[r.len() - 30..])
        } else {
            Self::spread(&r[..30]).min(Self::spread(&r[30..]))
        };
        self.j = j;
        let th = [22.0, 35.0];
        let want = th.iter().filter(|t| j >= **t).count() as i64;
        let keep = th.iter().filter(|t| j >= **t * 0.8).count() as i64;
        if want > self.level {
            self.level = want;
            self.calm = None;
        } else if keep < self.level {
            match self.calm {
                None => self.calm = Some(now_s),
                Some(c) if now_s - c >= 5.0 => {
                    self.level -= 1;
                    self.calm = Some(now_s);
                }
                _ => {}
            }
        } else {
            self.calm = None;
        }
    }
}

/// `app20/session/net_late.h` Tracker::Edge (N-KENAR).
#[derive(Default)]
struct Edge {
    hit_s: [f64; 3],
    hits: usize,
    hit_consumed: i64,
    step_s: [f64; 3],
    steps: usize,
    credit: f64,
}

struct Station {
    c: Client,
    due: f64,
    period: f64,
    aid: u8,
    keys: Vec<u16>,
    sent: BTreeMap<u64, u16>,
    hold: u32,
    held_set: u64,
    // net_late.h Tracker
    armed: bool,
    debt: f64,
    last_sub: i64,
    consumed: i64,
    over_from: i64,
    lag_run: u32,
    cush: Cushion,
    fed: u64,
    edge: Edge,
    slip: Rng,
    /// net_pace_frame's child phase lock: the parent's round reaches this station `lock_at` us after the parent's frame
    lock_at: f64,
    lock: f64,
    // results
    frames: u64,
    stalls: u64,
    early: u64,
    own_sub: u64,
    sets: u64,
    hash: BTreeMap<u32, u64>,
}

impl Station {
    fn reset_game(&mut self, due: f64) {
        self.due = due;
        self.sent.clear();
        self.hold = 0;
        self.held_set = u64::MAX;
        self.armed = false;
        self.debt = 2.0;
        self.last_sub = -1_000_000;
        self.consumed = 0;
        self.over_from = -1;
        self.lag_run = 0;
        self.cush = Cushion::default();
        self.fed = 0;
        self.edge = Edge { hit_consumed: -1_000_000, ..Edge::default() };
        self.frames = 0;
        self.stalls = 0;
        self.early = 0;
        self.own_sub = 0;
        self.sets = 0;
        self.hash.clear();
    }

    /// One frame at `now`; the next due time.
    fn frame(&mut self, now: u64, g: &Game, parent: f64) {
        self.frames += 1;
        let mut bad = false;
        let mut stalled = false;
        if self.hold > 0 {
            self.hold -= 1;
        } else if let Some(set) = self.c.ds_take_set() {
            let n = set.n as u64;
            self.sets += 1;
            self.consumed += 1;
            self.hash.insert(set.n, hash64(&[&(set.recv_bitmap as u16).to_le_bytes()[..], &set.data[..]].concat()));
            let (j, i, busy_ok) = match self.c.ds.as_ref() {
                Some(d) => (d.j, d.next_input(), !d.closing()),
                None => (0, 0, false),
            };
            if let Some(r) = set.slot(self.aid) {
                if n >= j {
                    if let Some(k) = self.sent.remove(&(n - j)) {
                        // layer C's own_lag_bad: the station sees a substitute only when it differs from what it sent
                        bad = u16::from_le_bytes([r[8], r[9]]) != k;
                    }
                }
            }
            if busy_ok {
                let k = self.keys[(i as usize) % self.keys.len()];
                self.sent.insert(i, k);
                self.c.ds_push_input(g.record(self.aid, i + j, k));
            }
            if g.round_start(n + 1) && self.held_set != n {
                self.held_set = n;
                self.hold = HOLD_FRAMES + (self.aid > 0 && self.slip.chance(g.slip)) as u32;
            } else if self.aid > 0 && g.screen_change(n + 1) && self.held_set != n {
                self.held_set = n;
                self.hold = self.slip.chance(g.slip) as u32;
            }
        } else if self.c.ds.is_some() {
            stalled = true;
            self.stalls += 1;
        }
        self.c.frame();
        // net_late.h Tracker::frame + the pacer's factor
        let l = g.l as i64;
        let queued = self.c.ds.as_ref().map_or(0, |d| d.buffered()) as i64;
        if bad {
            self.own_sub += 1;
            self.armed = true;
            self.last_sub = self.consumed;
        }
        if stalled {
            self.debt = (self.debt + 1.0).min(60.0);
        }
        if queued > l {
            if self.over_from < 0 {
                self.over_from = self.consumed;
            } else if self.consumed - self.over_from >= (l / 2).max(1) {
                self.armed = true;
            }
        } else {
            self.over_from = -1;
        }
        let rx = self.consumed as u64 + queued as u64;
        if self.armed && self.hold == 0 {
            for i in self.fed.max(rx.saturating_sub(60))..rx {
                self.cush.arrival(now as f64 / 1000.0, i);
            }
            self.cush.update(now as f64 / 1e6);
        }
        self.fed = rx;
        let cu = self.cush.level;
        let min_q = (1 + cu).clamp(1, l);
        let rtt = &self.c.link().rtt;
        let (mut lag_q, mut lag_floor) = (l, l + 1);
        if rtt.has_samples() {
            let q = (l as f64 - rtt.srtt_us() as f64 / F_US).floor() as i64 + 2 + cu;
            lag_q = q.clamp(1, l);
            lag_floor = q.clamp(min_q, l + 1);
        }
        self.lag_run = if self.armed && queued >= lag_floor { self.lag_run + 1 } else { 0 };
        let recent = self.consumed <= self.last_sub + l + 2;
        let debt_rule = self.armed && self.debt > 0.0 && queued >= min_q && (recent || queued >= l || queued >= lag_q);
        let lag_rule = self.armed && self.lag_run >= 6 && queued >= lag_floor;
        // [N-KENAR] Tracker::edge_poll
        let now_s = now as f64 / 1e6;
        let e = &mut self.edge;
        let room = rtt.has_samples() && l as f64 - rtt.srtt_us() as f64 / F_US >= 1.25;
        if !g.edge || !self.armed || !room || stalled || self.debt > 0.0 || self.cush.j >= 22.0 {
            e.hits = 0;
            e.credit = 0.0;
        } else if e.credit <= 0.0 && !(e.steps > 0 && now_s - e.step_s[(e.steps - 1) % 3] < 0.5) && bad && self.consumed >= e.hit_consumed + l + 2 {
            e.hit_consumed = self.consumed;
            e.hit_s[e.hits % 3] = now_s;
            e.hits += 1;
            if e.hits >= g.eh && now_s - e.hit_s[(e.hits + 3 - g.eh) % 3] <= g.ew && !(e.steps >= 3 && now_s - e.step_s[e.steps % 3] < 60.0) {
                e.step_s[e.steps % 3] = now_s;
                e.steps += 1;
                e.credit = g.es;
                e.hits = 0;
            }
        }
        let edge_rule = self.armed && self.edge.credit > 0.0 && queued >= min_q;
        let mut p = self.period;
        if g.pll && self.aid > 0 {
            // the round should land 0.6 frame after this station's frame
            let e = (parent + self.lock_at - self.due) / F_US - 0.6;
            let e = e - (e + 0.5).floor();
            self.lock = self.lock * 0.8 + e * 0.2;
            p *= 1.0 + (self.lock * 0.03).clamp(-0.015, 0.015);
        }
        if (debt_rule || lag_rule || edge_rule) && self.hold == 0 && g.factor > 1.0 {
            p /= g.factor;
            self.debt = (self.debt - (1.0 - 1.0 / g.factor)).max(0.0);
            self.edge.credit -= 1.0 - 1.0 / g.factor;
            if self.edge.credit < 1e-6 {
                self.edge.credit = 0.0;
            }
            self.early += 1;
        }
        self.due += p;
    }
}

#[derive(Clone, Copy)]
struct Game {
    l: u32,
    round: u64,
    busy: f64,
    factor: f64,
    edge: bool,
    slip: f64,
    eh: usize,
    ew: f64,
    es: f64,
    pll: bool,
}

impl Game {
    fn round_start(&self, n: u64) -> bool {
        n > 0 && n % self.round == 0
    }
    /// The message part's screens: one every 110 sets (the traces of docs/v37/N-KENAR.md: sets 1442, 1478, 1587, 1696, ...).
    fn screen_change(&self, n: u64) -> bool {
        let b = (self.round as f64 * (1.0 - self.busy)).ceil() as u64;
        self.busy > 0.0 && n % self.round >= b && (n % self.round - b) % 110 == 0
    }
    /// The battle- or menu-shaped record of `aid` for set `n`: TP released, the member set on aid 0, the RNG word of the set.
    fn record(&self, aid: u8, n: u64, keys: u16) -> Vec<u8> {
        let mut v = vec![0u8; 32];
        v[6] = 3;
        v[0x08..0x0A].copy_from_slice(&keys.to_le_bytes());
        let busy = (n % self.round) as f64 >= self.round as f64 * (1.0 - self.busy);
        v[0x0A] = if busy { 0x0B } else { 0x09 };
        v[0x0B] = if aid == 0 { 0xFF } else { 0 };
        v[0x0C..0x10].copy_from_slice(&((n as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
        v
    }
}

// ------------------------------------------------------------------ the room

struct Opt {
    secs: f64,
    burst_ms: f64,
    lobby_s: f64,
    game: Game,
    policy: Option<u32>,
    hitch: Option<(f64, f64)>,
    idle: bool,
    late_start: f64,
    events: Option<std::fs::File>,
}

struct Out {
    l: u32,
    why: String,
    /// room speed: sets per second of wall time, the round holds left out
    speed: f64,
    worst10: f64,
    stations: Vec<serde_json::Value>,
    waits: serde_json::Value,
    tick: serde_json::Value,
    lcap: serde_json::Value,
    diff: u64,
    common: u64,
    asserts: u64,
}

fn addr(i: usize, g: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 7, g as u8, i as u8 + 1)), 21000)
}

struct Net {
    relay: Relay,
    st: Vec<Station>,
    up: Vec<Dir>,
    down: Vec<Dir>,
    addrs: Vec<SocketAddr>,
    ev: Vec<Vec<Record>>,
    marks: Vec<(u64, [u8; 8])>,
    now: u64,
}

impl Net {
    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.st.len() {
            for d in self.st[i].c.poll(now) {
                self.up[i].submit(now, d);
            }
            while let Some(d) = self.up[i].due(now) {
                self.relay.on_datagram(now, self.addrs[i], &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for e in self.relay.take_events() {
            if let RelayEvent::SlowMark { marks, .. } = e {
                self.marks.push((now, marks));
            }
        }
        for o in self.relay.take_out() {
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
                self.down[i].submit(now, o.bytes);
            }
        }
        for i in 0..self.st.len() {
            while let Some(d) = self.down[i].due(now) {
                self.st[i].c.on_datagram(now, &d);
            }
            for e in self.st[i].c.take_events() {
                if let ClientEvent::R(r) = e {
                    self.ev[i].push(r);
                }
            }
        }
    }

    /// Up to `end`: the stations' frames at their due times, everything else at the next event (at most 1 ms on).
    fn run(&mut self, end: u64, g: &Game) {
        while self.now < end {
            let parent = self.st[0].due;
            for s in &mut self.st {
                while s.due <= self.now as f64 {
                    s.frame(self.now, g, parent);
                }
            }
            self.step();
            let mut t = self.now + 1000;
            for i in 0..self.st.len() {
                t = t.min(self.st[i].due.ceil() as u64);
                for d in [&self.up[i], &self.down[i]] {
                    if let Some(x) = d.q.front() {
                        t = t.min(x.0);
                    }
                }
            }
            self.now = t.max(self.now + 20).min(end.max(self.now + 1));
        }
    }

    fn take_r(&mut self, i: usize) -> Vec<Record> {
        std::mem::take(&mut self.ev[i])
    }
}

/// `games` games of one lobby room (a relay room each, as the lobby opens them; the session history follows the name).
fn play(room: &Room, cfg: &RelayConfig, opt: &mut Opt, seed: u64, games: usize) -> Vec<Out> {
    let n = room.wins.len();
    let mut relay = Relay::new_seeded(cfg.clone(), seed);
    let mut out = Vec::new();
    let mut now = 1_000u64;
    let mut wall0 = 1_797_000_000_000u64;
    for g in 0..games {
        let members: Vec<(Ticket, u8, u8)> =
            (0..n as u8).map(|s| (Ticket::dev(SECRET, "NG", s), s, if s == 0 { role::PARENT } else { role::CHILD })).collect();
        let id = relay.open_room(now, "NG", &members, 600_000_000, true);
        if let Some(c) = opt.policy {
            relay.set_room_l_max(id, c);
        }
        let mut rng = Rng::derive(seed, 0xA0 + g as u64);
        let total = opt.secs + opt.lobby_s + 20.0;
        let (mut up, mut down) = (Vec::new(), Vec::new());
        for w in &room.wins {
            let (mut u, mut d) = link(w, rng.next_u64(), total, opt.burst_ms);
            u.last = now;
            d.last = now;
            up.push(u);
            down.push(d);
        }
        let st = (0..n)
            .map(|s| {
                let mut c = ClientConfig::new(Ticket::dev(SECRET, "NG", s as u8), (seed << 16) + ((g as u64) << 8) + 1 + s as u64, 10 + now / 1000);
                c.mac = [0, 9, 0xBF, 0, 1, s as u8];
                let mut x = Station {
                    c: Client::new(c),
                    due: 0.0,
                    period: F_US * (1.0 + rng.uniform(-60.0, 60.0) * 1e-6),
                    aid: 0,
                    keys: if opt.idle { vec![0; 1] } else { synth_keys(&mut Rng::derive(seed, 0x100 + s as u64), 20_000) },
                    sent: BTreeMap::new(),
                    hold: 0,
                    held_set: 0,
                    armed: false,
                    debt: 0.0,
                    last_sub: 0,
                    consumed: 0,
                    over_from: 0,
                    lag_run: 0,
                    cush: Cushion::default(),
                    fed: 0,
                    edge: Edge::default(),
                    lock_at: 0.0,
                    lock: 0.0,
                    slip: Rng::derive(seed, 0x200 + s as u64),
                    frames: 0,
                    stalls: 0,
                    early: 0,
                    own_sub: 0,
                    sets: 0,
                    hash: BTreeMap::new(),
                };
                x.reset_game(now as f64 + rng.uniform(0.0, F_US));
                x
            })
            .collect();
        let mut net = Net { relay, st, up, down, addrs: (0..n).map(|i| addr(i, g)).collect(), ev: vec![Vec::new(); n], marks: Vec::new(), now };
        let gm = Game { l: 9, ..opt.game };
        let guard = net.now + 20_000_000;
        while !net.st.iter().all(|s| s.c.is_established()) && net.now < guard {
            net.run(net.now + 50_000, &gm);
        }
        assert!(net.st.iter().all(|s| s.c.is_established()), "not everyone is in");
        let ps = ParentState { bss_epoch: 1, state: parent_state::STARTED, entry_open: true, max_entry: 7, parent_max: 512, child_max: 48, mac: [0; 6] };
        net.st[0].c.send_r(&Record::ParentState(ps), true);
        net.run(net.now + 600_000, &gm);
        for k in 1..n {
            let a = AssocReq { bss_epoch: 1, assoc_epoch: 0, req_id: 1, child_slot: NO_SLOT, mac: [0, 9, 0xBF, 0, 1, k as u8], ssid: [0; SSID_LEN] };
            net.st[k].c.send_r(&Record::AssocReq(a), true);
            let mut done = false;
            let guard = net.now + 10_000_000;
            while !done && net.now < guard {
                net.run(net.now + 50_000, &gm);
                for r in net.take_r(0) {
                    let Record::AssocReq(a) = r else { continue };
                    done = true;
                    let resp = AssocResp { bss_epoch: a.bss_epoch, assoc_epoch: a.assoc_epoch, req_id: a.req_id, child_slot: a.child_slot, result: assoc_result::OK, aid: k as u8, parent_max: 512, child_max: 48 };
                    net.st[0].c.send_r(&Record::AssocResp(resp), true);
                }
            }
            assert!(done, "station {} did not associate", k);
            net.st[k].aid = k as u8;
            net.st[k].lock_at = 1000.0 * (room.wins[0][0].p50 + room.wins[k][0].p50) / 2.0
                + Rng::derive(seed, 0x300 + k as u64).uniform(0.0, F_US); // where in its frame the parent sends the round: not known, drawn
        }
        net.run(net.now + (opt.lobby_s * 1e6) as u64, &gm);
        let d = DsOpen { ds_epoch: 1, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: ((1u32 << n) - 1) as u16, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
        net.st[0].c.send_r(&Record::DsOpen(d), true);
        let t0 = net.now as f64;
        // a station starts its DataSharing at its own frame after the DS_OPEN reached it
        for (i, s) in net.st.iter_mut().enumerate() {
            let due = s.due.max(t0) + if i > 0 { opt.late_start * F_US } else { 0.0 };
            s.reset_game(due);
        }
        let start_guard = net.now + 10_000_000;
        while !net.st.iter().all(|s| s.c.ds.is_some()) && net.now < start_guard {
            net.run(net.now + 5_000, &gm);
        }
        assert!(net.st.iter().all(|s| s.c.ds.is_some()), "DataSharing did not open");
        let l = net.st[0].c.ds.as_ref().unwrap().l;
        let why = net.relay.counters.auto_l_why.clone();
        let gm = Game { l, ..gm };
        let t_start = net.now;
        let mut worst = f64::INFINITY;
        // room speed from the host's consumed sets (warm-up 5 s left out), holds taken off the wall time
        net.run(t_start + 5_000_000, &gm);
        let s0 = net.st[0].sets;
        let mut at = net.now;
        let t_meas = net.now;
        let h0 = s0 / gm.round;
        // `--hitch S:MS`: every S seconds one player's game (in turn) stands still for MS ms (a load, a system hitch)
        let mut hitch_at = opt.hitch.map(|(s, _)| net.now + (s * 1e6) as u64);
        let mut hitch_who = 1usize;
        while net.now < t_start + (opt.secs * 1e6) as u64 {
            let a = net.st[0].sets;
            if let (Some((s, ms)), Some(t)) = (opt.hitch, hitch_at) {
                if t <= at + 10_000_000 {
                    net.run(t.max(net.now), &gm);
                    let k = hitch_who % n;
                    net.st[k].due += ms * 1000.0;
                    net.st[k].debt = (net.st[k].debt + (ms * 1000.0 / F_US).min(8.0)).min(60.0);
                    hitch_who += 1;
                    hitch_at = Some(t + (s * 1e6) as u64);
                }
            }
            net.run(at + 10_000_000, &gm);
            let b = net.st[0].sets;
            let hold = (b / gm.round - a / gm.round) as f64 * HOLD_FRAMES as f64;
            worst = worst.min((b - a) as f64 / (10_000_000.0 / F_US - hold));
            at = net.now;
        }
        let s1 = net.st[0].sets;
        let holds = (s1 / gm.round - h0) as f64 * HOLD_FRAMES as f64;
        let speed = (s1 - s0) as f64 / ((net.now - t_meas) as f64 / F_US - holds);
        // ruling 133 on the stream: every set two stations consumed is the same
        let (mut diff, mut common) = (0u64, 0u64);
        for (k, h) in &net.st[0].hash {
            for s in &net.st[1..] {
                if let Some(x) = s.hash.get(k) {
                    common += 1;
                    diff += (x != h) as u64;
                }
            }
        }
        let mins = (net.now - t_start) as f64 / 60e6;
        let t_end = net.now;
        net.st[0].c.send_r(&Record::DsClose(DsClose { ds_epoch: 1, aid: 0, reason: ds_close_reason::END, final_n: None }), true);
        net.run(net.now + 1_000_000, &gm);
        let (recs, _) = net.relay.evlog.take();
        // N-KENAR: the time each slot was shown as marked (us)
        let (mut marked, mut level, mut mark_at) = ([0u64; 8], [0u8; 8], t_start);
        for (t, m) in net.marks.drain(..).chain([(t_end, [0u8; 8])]) {
            for k in 0..8 {
                marked[k] += if level[k] > 0 { t.saturating_sub(mark_at) } else { 0 };
            }
            level = m;
            mark_at = t;
        }
        let (mut waits, mut tick, mut lcap, mut lf2) = (serde_json::Value::Null, serde_json::Value::Null, serde_json::Value::Null, serde_json::Value::Null);
        for e in &recs {
            let mut e2 = e.clone();
            e2.t = wall0 + e.t / 1000;
            let line = e2.line("sim");
            let v: serde_json::Value = serde_json::from_str(&line).unwrap_or(serde_json::Value::Null);
            match e.ev {
                "late_fill2" => {
                    waits = v["waits"].clone();
                    lf2 = v.clone();
                }
                "tick_match" => tick = v.clone(),
                "match_lcap" => lcap = v.clone(),
                _ => {}
            }
            if let Some(f) = opt.events.as_mut() {
                use std::io::Write;
                let _ = writeln!(f, "{}", line);
            }
        }
        let sets = net.st[0].sets.max(1) as f64;
        let stations = net
            .st
            .iter()
            .enumerate()
            .map(|(i, s)| {
                let row = lf2["m"].as_array().and_then(|m| m.iter().find(|r| r[1].as_u64() == Some(i as u64)).cloned());
                let sub = row.as_ref().and_then(|r| r[2].as_u64()).unwrap_or(0);
                let age50 = row.as_ref().and_then(|r| r[7].as_u64()).unwrap_or(0);
                serde_json::json!({"p": room.names[i], "sub": sub as f64 / sets, "sub_s": sub, "age50": age50,
                    "stall_pm": s.stalls as f64 / mins, "early_pm": s.early as f64 / mins, "edge_pm": s.edge.steps as f64 / mins, "marked": marked[i] as f64 / (mins * 60e6),
                    "srtt": (s.c.link().rtt.srtt_us() / 100) as f64 / 10.0})
            })
            .collect();
        let c = &net.relay.counters;
        out.push(Out { l, why, speed, worst10: worst, stations, waits, tick, lcap, diff, common, asserts: c.i1_asserts + c.i2_asserts + c.i3_asserts });
        // everybody leaves; the room name keeps its history
        for s in &mut net.st {
            s.c.send_u(&Record::Bye(Bye { reason: 0 }));
        }
        net.run(net.now + 1_000_000, &gm);
        now = net.now + 1_000_000;
        wall0 += 1;
        relay = net.relay;
        relay.close_room(now, id);
    }
    out
}

fn mean(v: &[f64]) -> f64 {
    v.iter().sum::<f64>() / v.len().max(1) as f64
}

fn main() {
    let a = Args::from_env();
    let room0 = match a.get("--trace") {
        Some(p) => load(&p),
        None => synthetic(&a.get("--profile").unwrap_or_else(|| "m4".into())),
    };
    let on = |k: &str, d: bool| a.get(k).map_or(d, |v| v == "on");
    let seeds: u64 = a.parse("--seeds", 3);
    let first_seed: u64 = a.parse("--seed0", 1);
    let games: usize = a.parse("--games", 1);
    let json = a.has("--json");
    let mut cfg = RelayConfig::dedicated();
    cfg.k1_statue = true;
    cfg.evlog = true;
    cfg.late_fill = on("--late-fill", true);
    cfg.late_log_v2 = true;
    cfg.late_stale = a.parse("--stale", 60);
    cfg.late_margin_us = (a.parse::<f64>("--margin-ms", -5.0) * 1000.0) as i64;
    cfg.late_rtt_k = a.parse("--rtt-k", 2.0);
    cfg.slow_mark = true;
    cfg.slow_mark_subst = (60, 300);
    cfg.match_summary = true;
    let auto = a.get("--auto");
    let mut ceiling = None;
    if let Some(s) = &auto {
        for kv in s.split(',') {
            let (k, v) = kv.split_once('=').unwrap_or((kv, "on"));
            match k {
                "ceiling" => ceiling = v.parse().ok(),
                "first" => cfg.l_first_step = v.parse().unwrap(),
                "steady" => cfg.l_first_steady_ms = v.parse().unwrap(),
                "normal" => cfg.l_normal = v == "on",
                "spike" => cfg.l_spike_filter = v == "on",
                _ => panic!("--auto {}", k),
            }
        }
    }
    let ls: Vec<u32> = if auto.is_some() {
        vec![0]
    } else {
        a.get("--l").unwrap_or_else(|| "2,3,4,5,6".into()).split(',').map(|x| x.trim().parse().unwrap()).collect()
    };
    let mut opt = Opt {
        secs: a.parse("--secs", 300.0),
        burst_ms: a.parse("--burst-ms", 120.0),
        lobby_s: a.parse("--lobby", 7.0),
        game: Game { l: 0, round: a.parse("--round", 6000), busy: a.parse("--busy", 0.2), factor: a.parse("--factor", 2.0), edge: on("--edge", true), slip: a.parse("--slip", 0.0), eh: a.parse("--eh", 2), ew: a.parse("--ew", 10.0), es: a.parse("--es", 1.0), pll: on("--pll", true) },
        policy: ceiling,
        idle: on("--idle", false),
        late_start: a.parse("--late-start", 0.0),
        hitch: a.get("--hitch").map(|v| {
            let (s, ms) = v.split_once(':').expect("--hitch S:MS");
            (s.parse().unwrap(), ms.parse().unwrap())
        }),
        events: a.get("--events").map(|p| std::fs::File::create(p).expect("--events")),
    };
    let label = a.get("--label").unwrap_or_else(|| a.get("--profile").unwrap_or_else(|| "trace".into()));
    if !json {
        println!("{:<10} {:>2} | {:>6} {:>6} {:>6} | {:>6} {:>7} {:>7} | {:>6} {:>6} {:>7} | {:>7} {:>6} {:>7} | {}", "room", "L", "speed", "worst", "ratio", "A sub", "A stl/m", "A age", "o sub", "o max", "o stl/m", "busy/m", "idle/m", "stale/m", "diff/common");
    }
    for l in ls {
        cfg.l_policy = if auto.is_some() { LPolicy::Auto { min: 2, max: 9, history_s: 60.0 } } else { LPolicy::Fixed(l) };
        let mut rows: Vec<Vec<Out>> = Vec::new();
        for seed in first_seed..first_seed + seeds {
            rows.push(play(&room0, &cfg, &mut opt, seed, games));
        }
        for g in 0..games {
            let v: Vec<&Out> = rows.iter().map(|r| &r[g]).collect();
            let mins = opt.secs / 60.0;
            let per = |o: &Out, a_only: bool, key: &str| -> Vec<f64> {
                o.stations.iter().filter(|s| (s["p"] == "A") == a_only).map(|s| s[key].as_f64().unwrap_or(0.0)).collect()
            };
            let all = |a_only: bool, key: &str| -> Vec<f64> { v.iter().flat_map(|o| per(o, a_only, key)).collect() };
            let w = |k: &str| mean(&v.iter().map(|o| o.waits[k].as_f64().unwrap_or(0.0) / mins).collect::<Vec<_>>());
            let ls: Vec<u32> = v.iter().map(|o| o.l).collect();
            let row = serde_json::json!({
                "room": label, "game": g + 1, "l": ls, "why": v[0].why,
                "speed": mean(&v.iter().map(|o| o.speed).collect::<Vec<_>>()),
                "worst10": v.iter().map(|o| o.worst10).fold(f64::INFINITY, f64::min),
                "ratio": mean(&v.iter().map(|o| o.tick["mean"].as_f64().unwrap_or(0.0)).collect::<Vec<_>>()),
                "a_sub": mean(&all(true, "sub")), "a_stall": mean(&all(true, "stall_pm")), "a_age": mean(&all(true, "age50")),
                "o_sub": mean(&all(false, "sub")), "o_sub_max": all(false, "sub").into_iter().fold(0.0, f64::max), "o_stall": mean(&all(false, "stall_pm")),
                "waits_pm": {"set_busy": w("set_busy"), "not_idle": w("not_idle"), "stale": w("stale"), "no_record": w("no_record")},
                "rec_l": v.iter().map(|o| o.lcap["rec_l"].clone()).collect::<Vec<_>>(),
                "cause": v.iter().map(|o| o.lcap["cause"].clone()).collect::<Vec<_>>(),
                "diff": v.iter().map(|o| o.diff).sum::<u64>(), "common": v.iter().map(|o| o.common).sum::<u64>(),
                "asserts": v.iter().map(|o| o.asserts).sum::<u64>(),
                "o_early": mean(&all(false, "early_pm")), "o_edge": mean(&all(false, "edge_pm")), "o_marked": mean(&all(false, "marked")),
                "o_marked_max": all(false, "marked").into_iter().fold(0.0, f64::max),
                "a_early": mean(&all(true, "early_pm")), "a_edge": mean(&all(true, "edge_pm")), "a_marked": mean(&all(true, "marked")),
                "stations": v[0].stations,
            });
            if json {
                println!("{}", row);
            } else {
                println!(
                    "{:<10} {:>2} | {:>6.4} {:>6.4} {:>6.4} | {:>5.1}% {:>7.1} {:>7.1} | {:>5.2}% {:>5.2}% {:>7.1} | {:>7.1} {:>6.1} {:>7.1} | {}/{}{} | early {:.1} edge {:.2} marked {:.1}% max {:.1}% (A {:.1} {:.2} {:.1}%)",
                    label, ls.iter().map(|x| x.to_string()).collect::<Vec<_>>().join("/"), row["speed"].as_f64().unwrap(), row["worst10"].as_f64().unwrap(), row["ratio"].as_f64().unwrap(),
                    row["a_sub"].as_f64().unwrap() * 100.0, row["a_stall"].as_f64().unwrap(), row["a_age"].as_f64().unwrap(),
                    row["o_sub"].as_f64().unwrap() * 100.0, row["o_sub_max"].as_f64().unwrap() * 100.0, row["o_stall"].as_f64().unwrap(),
                    w("set_busy"), w("not_idle"), w("stale"), row["diff"], row["common"],
                    if row["asserts"].as_u64() != Some(0) { " ASSERTS" } else { "" },
                    row["o_early"].as_f64().unwrap(), row["o_edge"].as_f64().unwrap(), row["o_marked"].as_f64().unwrap() * 100.0, row["o_marked_max"].as_f64().unwrap() * 100.0,
                    row["a_early"].as_f64().unwrap(), row["a_edge"].as_f64().unwrap(), row["a_marked"].as_f64().unwrap() * 100.0
                );
            }
        }
    }
}
