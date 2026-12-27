//! SLOWLOG (3.1, ACIK_ISLER CANLI30-SLOW): a per-member time series of a
//! running DataSharing session in the event log, so a slow stretch of a
//! match ("the whole room ran at 0.80 for 30 s") can be attributed to the
//! member the room waited for instead of guessed.
//!
//! One `tick_member` record per 10-s window and session, written next to the
//! window's `tick_ratio` (the windows are the same: aligned on the DS_OPEN,
//! evaluated 0.5 s after their end). Observation only: the accumulators are
//! fed from the places the relay already visits (a DS_INPUT arriving, a
//! datagram's RTT sample, a stall, a composed set), do O(1) work on fixed
//! arrays (no allocation per set; one small window record per 10 s), exist
//! only with `RelayConfig::evlog` on, and nothing the relay sends or decides
//! depends on them.
//!
//! **Blame rule.** The relay notes the arrival time of every accepted input
//! (member, input index) in a fixed ring. When a set is composed, the member
//! whose input for that set arrived last is the one "the room waited for".
//! The wait it caused is the time the composer idled for it:
//! `arrival(last) - max(arrival(second to last), composition of the previous
//! set)`. The second term matters when one late packet releases a burst of
//! queued sets: only the first of them waited, the rest were composed at the
//! same instant, so the summed waits of a window never exceed its length. A
//! tie for last place (the same instant) blames nobody. Per member and window
//! the record sums how often it was last, the summed and longest wait, and
//! how many waits exceeded one and three DS frames. Sets that carry no
//! arrival of a member (statues, party-driven stations, L start sets) are
//! credited to nobody.
//!
//! **Record** (`ev` `tick_member`, schema in docs/SERVER_EVLOG.md):
//! `{"ds":1,"w":3,"t0":30,"l":2,"sets":590,"speed":0.987,"ratio":0.99,
//! "dur":10,"mv":2,"m":[[slot,aid,...],...]}`; `speed` = sets / `dur` s /
//! 59.8261 (every composition with records counts, so a menu pause lowers
//! it; the `ratio` of the same window skips pauses and is what the CLI
//! flags, together with any wait above 200 ms, `wl`); `dur` is below 10 only for the last, partial window. Each member row holds
//! [`MEMBER_COLS`] in order. About 55 bytes per member: ~700 bytes per room
//! and window, ~250 KB per hour for 8 players.
//!
//! Privacy: slot and aid only (both already logged by `ds_open`, `stall`,
//! `rtt`); no name, address or token.

use std::collections::VecDeque;

use serde_json::{json, Value};

use super::Relay;
use crate::dsseq::{ComposedSet, Sequencer, INPUT_WINDOW};

/// Columns of one member row (`m` of a `tick_member` record), in order:
/// slot, aid, rtt samples, rtt p50 / p95 / max (ms), times the member's
/// input arrived last, summed wait it caused (ms), longest wait (ms), waits
/// above one DS frame, waits above three frames, duplicate inputs, inputs
/// that arrived ahead of a missing one, stalls begun in the window; rows
/// v2 (CILA2) add the member's datagrams the relay received in the window
/// and those of its uplink lost (seq advance minus received: SLOWLOG-LOSS),
/// and its waits above 200 ms ([`LONG_WAIT_US`], the gaps the window's
/// `ratio` does not count: SLOWLOG-LONG).
pub const MEMBER_COLS: &[&str] = &[
    "slot", "aid", "n", "p50", "p95", "max", "last", "wait_ms", "wmax_ms", "w1", "w3", "dup", "ooo", "stall", "rx",
    "lost", "wl",
];
/// Schema version of the member rows (`mv`): 1 = the first 14 columns,
/// 2 = 1 + `rx`, `lost`, `wl` appended (a v1 reader reads the first 14).
pub const ROWS_VERSION: u32 = 2;
/// SLOWLOG-LONG: a wait longer than this is counted in `wl` (the tick
/// rule's long gap, [`super::LR_GAP_LONG_US`]: the window's `ratio` skips
/// it, so the room speed alone would not show it).
pub const LONG_WAIT_US: u64 = super::LR_GAP_LONG_US;
/// Window length (the `tick_ratio` window).
pub const WIN_US: u64 = super::ladapt::TICK_WINDOW_US;
/// Arrival times kept per member (inputs): twice the sequencer's input
/// window, so an index can never be overwritten before it is composed.
const ARR_N: usize = 128;
/// RTT histogram buckets per member and window: 1 ms below 32 ms, 8 ms up
/// to 288 ms, 32 ms up to 1024 ms, then one top bucket (1024 ms or more).
/// CILA2 SLOWLOG-RTTCAP: the top bucket began at 280 ms and its p50 / p95
/// printed 284 for any RTT above; now a quantile below 1 s is within half a
/// bucket, and one in the top bucket prints 1024 (= "1 s or more"; `max`
/// stays exact).
const RTT_B: usize = 88;
/// Window records kept at most (a window is taken ~0.5 s after its end).
const WINS_MAX: usize = 8;
const NO_SLOT: u8 = 255;

fn frame_us() -> u64 {
    (1e6 / crate::DS_FRAME_HZ) as u64
}

pub fn rtt_bucket(us: u32) -> usize {
    let ms = (us / 1000) as usize;
    if ms < 32 {
        ms
    } else if ms < 288 {
        32 + (ms - 32) / 8
    } else {
        64 + ((ms - 288) / 32).min(RTT_B - 65)
    }
}

/// A representative ms of a bucket (exact below 32 ms, the middle up to
/// 1024 ms, the lower bound of the top bucket).
fn rtt_bucket_ms(b: usize) -> u32 {
    if b < 32 {
        b as u32
    } else if b < 64 {
        (32 + (b - 32) * 8 + 4) as u32
    } else if b < RTT_B - 1 {
        (288 + (b - 64) * 32 + 16) as u32
    } else {
        1024
    }
}

/// One member in one window.
#[derive(Clone, Debug)]
pub struct MemberWin {
    pub slot: u8,
    rtt_n: u32,
    rtt_max_us: u32,
    rtt_h: [u16; RTT_B],
    pub last: u32,
    pub wait_us: u64,
    pub wait_max_us: u32,
    pub w1: u32,
    pub w3: u32,
    pub dup: u32,
    pub ooo: u32,
    pub stall: u32,
    /// SLOWLOG-LOSS: datagrams of the member the relay accepted, and how far
    /// its highest datagram seq advanced, in the window
    pub rx: u32,
    pub span: u32,
    /// SLOWLOG-LONG: waits above [`LONG_WAIT_US`]
    pub wl: u32,
}

impl MemberWin {
    fn new() -> MemberWin {
        MemberWin {
            slot: NO_SLOT,
            rtt_n: 0,
            rtt_max_us: 0,
            rtt_h: [0; RTT_B],
            last: 0,
            wait_us: 0,
            wait_max_us: 0,
            w1: 0,
            w3: 0,
            dup: 0,
            ooo: 0,
            stall: 0,
            rx: 0,
            span: 0,
            wl: 0,
        }
    }

    fn active(&self) -> bool {
        self.rtt_n > 0 || self.last > 0 || self.dup > 0 || self.ooo > 0 || self.stall > 0 || self.rx > 0
    }

    /// SLOWLOG-LOSS: the member's uplink datagrams lost in the window (seq
    /// advance minus accepted; a datagram that arrived out of order after
    /// the window it was missed in counts there as lost, here as received,
    /// so a window never goes below 0).
    pub fn lost(&self) -> u32 {
        self.span.saturating_sub(self.rx)
    }

    /// RTT quantile (ms) from the histogram, never above the exact max.
    pub fn rtt_q_ms(&self, p: f64) -> u32 {
        if self.rtt_n == 0 {
            return 0;
        }
        let need = ((self.rtt_n as f64 * p).ceil() as u32).max(1);
        let mut acc = 0u32;
        for (b, c) in self.rtt_h.iter().enumerate() {
            acc += *c as u32;
            if acc >= need {
                return rtt_bucket_ms(b).min(self.rtt_max_us / 1000);
            }
        }
        self.rtt_max_us / 1000
    }

    fn row(&self, aid: usize) -> Value {
        json!([
            self.slot,
            aid,
            self.rtt_n,
            self.rtt_q_ms(0.5),
            self.rtt_q_ms(0.95),
            self.rtt_max_us / 1000,
            self.last,
            self.wait_us / 1000,
            self.wait_max_us / 1000,
            self.w1,
            self.w3,
            self.dup,
            self.ooo,
            self.stall,
            self.rx,
            self.lost(),
            self.wl
        ])
    }
}

/// One window of one session.
#[derive(Clone, Debug)]
pub struct WinAcc {
    pub idx: u32,
    /// compositions with records
    pub sets: u32,
    /// by aid
    pub m: [MemberWin; 8],
}

impl WinAcc {
    pub fn new(idx: u32) -> WinAcc {
        WinAcc {
            idx,
            sets: 0,
            m: std::array::from_fn(|_| MemberWin::new()),
        }
    }

    /// Credit the wait of one composed set. `arr` holds (aid, arrival us)
    /// of the members whose arrival is known; with fewer than two, or a tie
    /// for the last place, nobody is blamed. `prev` is the composition time
    /// of the previous set: the room did not wait before it, nor during the
    /// one DS frame after it (the normal pace), so the wait is
    /// `last - max(second, prev + 1 frame)`.
    pub fn credit(&mut self, arr: &[(u8, u64)], prev: u64) {
        if arr.len() < 2 {
            return;
        }
        let (mut best, mut best_t, mut second_t) = (arr[0].0, arr[0].1, 0u64);
        let mut have_second = false;
        for &(a, t) in &arr[1..] {
            if t > best_t {
                second_t = best_t;
                have_second = true;
                best = a;
                best_t = t;
            } else if !have_second || t > second_t {
                second_t = t;
                have_second = true;
            }
        }
        if best_t == second_t || best >= 8 {
            return;
        }
        // only the excess over one DS frame since the previous composition
        // is a wait: even a healthy room composes one set per frame, so the
        // member that always arrives last is not blamed for the frame itself
        let wait = best_t - second_t.max(prev.saturating_add(frame_us())).min(best_t);
        let m = &mut self.m[best as usize];
        m.last += 1;
        m.wait_us += wait;
        m.wait_max_us = m.wait_max_us.max(wait.min(u32::MAX as u64) as u32);
        let f = frame_us();
        if wait > f {
            m.w1 += 1;
        }
        if wait > 3 * f {
            m.w3 += 1;
        }
        if wait > LONG_WAIT_US {
            m.wl += 1;
        }
    }

    /// The `tick_member` fields. `part_us`: the window's length when it is
    /// shorter than [`WIN_US`] (the last one).
    pub fn fields(
        &self,
        epoch: u32,
        t0_s: u64,
        l: u32,
        ratio: Option<f64>,
        part_us: Option<u64>,
    ) -> Vec<(&'static str, Value)> {
        let dur = part_us.unwrap_or(WIN_US).max(1) as f64 / 1e6;
        let speed = self.sets as f64 / dur / crate::DS_FRAME_HZ;
        let mut f: Vec<(&'static str, Value)> = vec![
            ("ds", epoch.into()),
            ("w", self.idx.into()),
            ("t0", t0_s.into()),
            ("l", l.into()),
            ("sets", self.sets.into()),
            ("speed", ((speed * 1000.0).round() / 1000.0).into()),
            ("ratio", ratio.into()),
        ];
        f.push(("dur", ((dur * 10.0).round() / 10.0).into()));
        f.push(("mv", ROWS_VERSION.into()));
        let rows: Vec<Value> = self.m.iter().enumerate().filter(|(_, m)| m.active()).map(|(a, m)| m.row(a)).collect();
        f.push(("m", Value::Array(rows)));
        f
    }
}

/// The accumulators of one DataSharing session (`RoomDs::slow`).
#[derive(Debug)]
pub struct DsSlow {
    opened: u64,
    /// composition time of the newest set with records
    prev_t: u64,
    /// (input index, arrival us) per aid, by index modulo [`ARR_N`]
    arr: Box<[[(u64, u64); ARR_N]; 8]>,
    wins: VecDeque<WinAcc>,
    /// SLOWLOG-LOSS: per aid, (session, highest datagram seq, datagrams
    /// accepted) of its link at the previous sample
    up: [Option<(u64, u32, u64)>; 8],
}

impl DsSlow {
    pub fn new(opened: u64) -> DsSlow {
        DsSlow {
            opened,
            prev_t: opened,
            arr: Box::new([[(u64::MAX, 0); ARR_N]; 8]),
            wins: VecDeque::with_capacity(WINS_MAX),
            up: [None; 8],
        }
    }

    /// SLOWLOG-LOSS: the member's link counters after a datagram with a new
    /// highest seq (`sid` its session: a new session starts a new count;
    /// the first sample of one only sets the base).
    pub fn uplink(&mut self, t: u64, aid: u8, slot: u8, sid: u64, seq_hi: u32, accepted: u64) {
        if aid >= 8 {
            return;
        }
        let prev = self.up[aid as usize].replace((sid, seq_hi, accepted));
        let Some((_, phi, pacc)) = prev.filter(|p| p.0 == sid) else {
            return;
        };
        let k = self.win_ix(t);
        let m = &mut self.wins[k].m[aid as usize];
        m.slot = slot;
        m.span = m.span.saturating_add(seq_hi.saturating_sub(phi));
        m.rx = m.rx.saturating_add(accepted.saturating_sub(pacc).min(u32::MAX as u64) as u32);
    }

    /// Index in `wins` of the window that holds time `t` (made on demand).
    fn win_ix(&mut self, t: u64) -> usize {
        let idx = (t.saturating_sub(self.opened) / WIN_US) as u32;
        match self.wins.back() {
            Some(b) if b.idx >= idx => {
                // compositions are in time order; an older time lands in
                // the newest window rather than being lost
                self.wins.len() - 1
            }
            _ => {
                if self.wins.len() >= WINS_MAX {
                    self.wins.pop_front();
                }
                self.wins.push_back(WinAcc::new(idx));
                self.wins.len() - 1
            }
        }
    }

    /// A composition that carries records.
    pub fn set(&mut self, t: u64) {
        let k = self.win_ix(t);
        self.wins[k].sets = self.wins[k].sets.saturating_add(1);
        self.prev_t = self.prev_t.max(t);
    }

    /// An RTT sample of the member's datagram.
    pub fn rtt(&mut self, t: u64, aid: u8, slot: u8, rtt_us: u32) {
        if aid >= 8 || rtt_us == 0 {
            return;
        }
        let k = self.win_ix(t);
        let m = &mut self.wins[k].m[aid as usize];
        m.slot = slot;
        m.rtt_n = m.rtt_n.saturating_add(1);
        m.rtt_max_us = m.rtt_max_us.max(rtt_us);
        let b = &mut m.rtt_h[rtt_bucket(rtt_us)];
        *b = b.saturating_add(1);
    }

    /// The member's link went quiet (a `stall` begins).
    pub fn stall(&mut self, t: u64, aid: u8, slot: u8) {
        if aid >= 8 {
            return;
        }
        let k = self.win_ix(t);
        let m = &mut self.wins[k].m[aid as usize];
        m.slot = slot;
        m.stall += 1;
    }

    /// A DS_INPUT of `count` inputs from index `first_i`; `ack` is the next
    /// index the sequencer needed from the member before the datagram.
    pub fn inputs(&mut self, t: u64, aid: u8, slot: u8, first_i: u64, count: usize, ack: u64) {
        if aid >= 8 {
            return;
        }
        let k = self.win_ix(t);
        let m = &mut self.wins[k].m[aid as usize];
        m.slot = slot;
        let mut exp = ack;
        for off in 0..count as u64 {
            let i = first_i + off;
            let e = &mut self.arr[aid as usize][(i % ARR_N as u64) as usize];
            if i < ack || e.0 == i {
                m.dup += 1;
                continue;
            }
            if i >= ack + INPUT_WINDOW {
                continue; // refused by the sequencer
            }
            *e = (i, t);
            if i == exp {
                exp += 1;
            } else {
                m.ooo += 1;
            }
        }
    }

    /// Sets the sequencer composed at time `t`: credit each one's wait.
    pub fn composed(&mut self, t: u64, seq: &Sequencer, sets: &[ComposedSet]) {
        for s in sets {
            if s.recv_bitmap == 0 {
                continue;
            }
            let mut arr = [(0u8, 0u64); 8];
            let mut k = 0;
            for a in 0..8u8 {
                if s.recv_bitmap & (1 << a) == 0 {
                    continue;
                }
                let Some((_, j)) = seq.member_kj(a) else {
                    continue;
                };
                let Some(i) = s.n.checked_sub(j) else {
                    continue;
                };
                let e = self.arr[a as usize][(i % ARR_N as u64) as usize];
                if e.0 == i {
                    arr[k] = (a, e.1);
                    k += 1;
                }
            }
            if k >= 2 {
                let w = self.win_ix(t);
                let prev = self.prev_t;
                self.wins[w].credit(&arr[..k], prev);
            }
            self.prev_t = self.prev_t.max(t);
        }
    }

    /// The accumulator of window `idx` (older ones are discarded).
    pub fn take(&mut self, idx: u32) -> Option<WinAcc> {
        while self.wins.front().map_or(false, |w| w.idx < idx) {
            self.wins.pop_front();
        }
        if self.wins.front().map_or(false, |w| w.idx == idx) {
            self.wins.pop_front()
        } else {
            None
        }
    }
}

impl Relay {
    /// The accumulators of the running session `sid` belongs to, with the
    /// member's aid and slot (None without evlog, a session or a match).
    fn slow_of(&mut self, sid: u64) -> Option<(&mut DsSlow, u8, u8)> {
        let s = self.sessions.get(&sid)?;
        let (room, slot) = (s.room, s.slot);
        let sd = s.ds.as_ref()?;
        let (aid, epoch) = (sd.aid, sd.epoch);
        let ds = self.rooms.get_mut(&room)?.ds.as_mut()?;
        if ds.epoch != epoch {
            return None;
        }
        Some((ds.slow.as_deref_mut()?, aid, slot))
    }

    /// An RTT sample of a datagram of session `sid` (one with a new highest
    /// seq), and (SLOWLOG-LOSS) its link's receive counters after it.
    pub(super) fn slow_rtt(&mut self, now: u64, sid: u64, rtt_us: u32) {
        let up = self.sessions.get(&sid).map(|s| (s.link.stats.rx_seq_highest, s.link.stats.rx_accepted));
        if let Some((sl, aid, slot)) = self.slow_of(sid) {
            sl.rtt(now, aid, slot, rtt_us);
            if let Some((hi, acc)) = up {
                sl.uplink(now, aid, slot, sid, hi, acc);
            }
        }
    }

    /// Session `sid` stalled.
    pub(super) fn slow_stall(&mut self, now: u64, sid: u64) {
        if let Some((sl, aid, slot)) = self.slow_of(sid) {
            sl.stall(now, aid, slot);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const F: u64 = 16_715;

    #[test]
    fn blame_goes_to_the_last_by_the_gap_to_the_second() {
        let mut w = WinAcc::new(0);
        // aid 2 last by 40 ms over aid 1; aid 0 first; the first frame
        // after the previous composition (t=0) is not a wait
        w.credit(&[(0, 1_000), (1, 5_000), (2, 45_000)], 0);
        assert_eq!(w.m[2].last, 1);
        assert_eq!(w.m[2].wait_us as u64, 45_000 - F);
        assert_eq!(w.m[2].wait_max_us as u64, 45_000 - F);
        assert_eq!((w.m[2].w1, w.m[2].w3), (1, 0));
        assert_eq!(w.m[0].last + w.m[1].last, 0);
        // order of the array does not matter; 4 frames is above three
        w.credit(&[(2, 100_000), (1, 100_000 + 4 * F + 1), (0, 90_000)], 0);
        assert_eq!(w.m[1].last, 1);
        assert_eq!(w.m[1].wait_us as u64, 4 * F + 1 - 0);
        assert_eq!((w.m[1].w1, w.m[1].w3), (1, 1));
        // the longest wait is kept, the sum adds up
        w.credit(&[(1, 10), (2, 20)], 0);
        assert_eq!(w.m[2].last, 2);
        // arrived within one frame of the previous composition: last, no wait
        assert_eq!(w.m[2].wait_us as u64, 45_000 - F);
        assert_eq!(w.m[2].wait_max_us as u64, 45_000 - F);
    }

    #[test]
    fn ties_and_single_arrivals_blame_nobody() {
        let mut w = WinAcc::new(0);
        w.credit(&[(0, 500), (1, 500)], 0);
        w.credit(&[(3, 500)], 0);
        w.credit(&[], 0);
        w.credit(&[(0, 500), (1, 500), (2, 400)], 0);
        assert!(w.m.iter().all(|m| m.last == 0 && m.wait_us == 0));
        // a tie for second is still a clear last
        w.credit(&[(0, 50_000), (1, 50_000), (2, 90_000)], 0);
        assert_eq!((w.m[2].last, w.m[2].wait_us), (1, 40_000));
    }

    /// One late packet releases a burst of queued sets: only the first of
    /// them waited, so the summed wait is the stall, not the stall times
    /// the number of sets; and the room never waited before the previous
    /// composition.
    #[test]
    fn a_burst_is_one_wait_not_many() {
        // aid 0 delivered sets 0..4 early (t = 1000 + 17k ms); aid 1 stalled
        // and delivers all five at t = 400_000
        let mut w = WinAcc::new(0);
        let mut prev = 0u64;
        for k in 0..5u64 {
            w.credit(&[(0, 1_000 + k * 16_715), (1, 400_000)], prev);
            prev = 400_000;
        }
        assert_eq!(w.m[1].last, 5);
        assert_eq!(w.m[1].wait_us as u64, 400_000 - F, "first set only");
        assert_eq!(w.m[1].wait_max_us as u64, 400_000 - F);
        assert_eq!(w.m[1].w3, 1);
        // previous set composed after the second arrival: shorter wait
        let mut w = WinAcc::new(0);
        w.credit(&[(0, 1_000), (1, 100_000)], 70_000);
        assert_eq!(w.m[1].wait_us as u64, 100_000 - (70_000 + F));
        // previous set composed at or after the last arrival: no wait
        w.credit(&[(0, 1_000), (1, 100_000)], 100_000);
        assert_eq!((w.m[1].last, w.m[1].wait_us), (2, 100_000 - (70_000 + F)));
    }

    /// A steady slow link that always delivers last (one frame behind the
    /// others) is the pacer, not the culprit: it is credited no wait, while
    /// a different, spiky member that stalls the room is.
    #[test]
    fn a_steady_pacer_is_not_blamed_but_the_spiky_one_is() {
        let mut w = WinAcc::new(0);
        let mut prev = 2 * F;
        // 100 healthy sets: aid 1 (pacer) always last by 30 ms over aid 0,
        // each set composed when the pacer's input arrives, one frame apart
        for k in 3..=102u64 {
            let t = k * F;
            w.credit(&[(0, t - 30_000), (2, t - 25_000), (1, t)], prev);
            prev = t;
        }
        assert_eq!(w.m[1].last, 100);
        assert_eq!(w.m[1].wait_us as u64, 0, "the frame itself is not a wait");
        // aid 2 stalls the room for 200 ms once
        let t = 102 * F + 200_000;
        w.credit(&[(0, t - 150_000), (1, t - 100_000), (2, t)], prev);
        assert_eq!(w.m[2].last, 1);
        assert_eq!(w.m[2].wait_us as u64, 100_000);
        assert_eq!(w.m[1].wait_us as u64, 0);
        assert_eq!(w.m[2].w3, 1);
    }

    #[test]
    fn rtt_quantiles_from_the_histogram() {
        let mut d = DsSlow::new(0);
        for _ in 0..90 {
            d.rtt(1, 2, 3, 20_000);
        }
        for _ in 0..10 {
            d.rtt(1, 2, 3, 150_000);
        }
        let w = d.take(0).unwrap();
        let m = &w.m[2];
        assert_eq!(m.slot, 3);
        assert_eq!(m.rtt_q_ms(0.5), 20);
        // 150 ms lands in an 8-ms bucket: within 4 ms, never above the max
        let p95 = m.rtt_q_ms(0.95);
        assert!((146..=150).contains(&p95), "{}", p95);
        assert_eq!(m.rtt_max_us / 1000, 150);
        // CILA2 SLOWLOG-RTTCAP: 500 ms is no longer the top bucket (280 ms
        // and up used to print 284); the top bucket starts at 1024 ms
        assert_eq!(rtt_bucket(500_000), 70);
        assert_eq!(rtt_bucket(1_023_999), RTT_B - 2);
        assert_eq!(rtt_bucket(1_024_000), RTT_B - 1);
        assert_eq!(rtt_bucket(60_000_000), RTT_B - 1);
    }

    /// CILA2 SLOWLOG-RTTCAP: p50 / p95 of RTTs above 280 ms are within half
    /// a bucket up to 1 s; above, the top bucket prints 1024 (never above
    /// the exact max).
    #[test]
    fn rtt_quantiles_above_280_ms() {
        for (rtt_ms, lo, hi) in [(300u32, 296u32, 304u32), (500, 484, 516), (900, 884, 916), (1_000, 984, 1_016)] {
            let mut d = DsSlow::new(0);
            for _ in 0..100 {
                d.rtt(1, 1, 1, rtt_ms * 1000);
            }
            let w = d.take(0).unwrap();
            let (p50, p95) = (w.m[1].rtt_q_ms(0.5), w.m[1].rtt_q_ms(0.95));
            assert!((lo..=hi).contains(&p50) && (lo..=hi).contains(&p95), "{} ms: p50 {} p95 {}", rtt_ms, p50, p95);
            assert!(p95 <= rtt_ms, "never above the max");
        }
        let mut d = DsSlow::new(0);
        for _ in 0..100 {
            d.rtt(1, 1, 1, 3_000_000);
        }
        let w = d.take(0).unwrap();
        assert_eq!((w.m[1].rtt_q_ms(0.5), w.m[1].rtt_q_ms(0.95), w.m[1].rtt_max_us / 1000), (1024, 1024, 3000));
        // every bucket's representative is inside the bucket
        for ms in (0..1_100u32).step_by(7) {
            let b = rtt_bucket(ms * 1000);
            let r = rtt_bucket_ms(b);
            assert_eq!(rtt_bucket(r * 1000), b, "{} ms -> bucket {} -> {} ms", ms, b, r);
        }
    }

    /// CILA2 SLOWLOG-LOSS: the uplink loss of a window is the member's seq
    /// advance minus the datagrams accepted; a new session starts a new
    /// base; another member is counted apart.
    #[test]
    fn uplink_loss_per_window_from_the_link_counters() {
        let mut d = DsSlow::new(0);
        // aid 2, session 7: the first sample only sets the base
        d.uplink(1_000, 2, 5, 7, 100, 90);
        // 300 datagrams sent (seq 100 -> 400), 270 of them arrived
        d.uplink(5_000_000, 2, 5, 7, 400, 360);
        // a late one (seq below the highest) arrives with the next sample
        d.uplink(9_000_000, 2, 5, 7, 410, 371);
        // aid 3 lost nothing
        d.uplink(1_000, 3, 6, 9, 10, 10);
        d.uplink(8_000_000, 3, 6, 9, 60, 60);
        // window 1: aid 2 reconnects (session 8): a new base, then 20 of 25
        d.uplink(11_000_000, 2, 5, 8, 1, 1);
        d.uplink(12_000_000, 2, 5, 8, 26, 21);
        let w0 = d.take(0).unwrap();
        assert_eq!((w0.m[2].rx, w0.m[2].span, w0.m[2].lost(), w0.m[2].slot), (281, 310, 29, 5));
        assert_eq!((w0.m[3].rx, w0.m[3].lost()), (50, 0));
        let w1 = d.take(1).unwrap();
        assert_eq!((w1.m[2].rx, w1.m[2].lost()), (20, 5));
        let row = w1.m[2].row(2);
        let cols = row.as_array().unwrap();
        assert_eq!(cols.len(), MEMBER_COLS.len());
        let at = |c: &str| cols[MEMBER_COLS.iter().position(|x| *x == c).unwrap()].as_u64().unwrap();
        assert_eq!((at("rx"), at("lost"), at("wl")), (20, 5, 0));
        // more received than sent in a window (out-of-order arrivals): 0, not negative
        let mut d = DsSlow::new(0);
        d.uplink(1, 1, 1, 3, 50, 40);
        d.uplink(2, 1, 1, 3, 51, 45);
        assert_eq!(d.take(0).unwrap().m[1].lost(), 0);
    }

    /// CILA2 SLOWLOG-LONG: a wait above 200 ms is counted in `wl` (the
    /// window's `ratio` skips such gaps); 200 ms itself is not.
    #[test]
    fn waits_above_200_ms_are_flagged() {
        let mut w = WinAcc::new(0);
        w.credit(&[(0, 0), (1, 200_000)], 0);
        assert_eq!((w.m[1].last, w.m[1].wl), (1, 0), "200 ms minus the frame is not above 200 ms");
        w.credit(&[(0, 1_000_000), (1, 1_000_000 + F + 200_001)], 1_000_000);
        assert_eq!(w.m[1].wl, 1);
        w.credit(&[(0, 3_000_000), (1, 3_900_000)], 3_000_000);
        assert_eq!((w.m[1].wl, w.m[1].w3), (2, 3));
    }

    #[test]
    fn windows_split_by_time_and_take_in_order() {
        let mut d = DsSlow::new(1_000_000);
        d.set(1_000_000 + 5_000_000);
        d.set(1_000_000 + 9_999_999);
        d.set(1_000_000 + 10_000_000);
        d.stall(1_000_000 + 12_000_000, 1, 4);
        assert_eq!(d.take(0).unwrap().sets, 2);
        let w1 = d.take(1).unwrap();
        assert_eq!((w1.sets, w1.m[1].stall, w1.m[1].slot), (1, 1, 4));
        assert!(d.take(2).is_none());
        // a window with no activity yields None; an older one is dropped
        d.set(1_000_000 + 45_000_000);
        assert!(d.take(3).is_none());
        assert_eq!(d.take(4).unwrap().sets, 1);
        // bounded
        for k in 0..100u64 {
            d.set(1_000_000 + 100_000_000 + k * WIN_US);
        }
        assert!(d.wins.len() <= WINS_MAX);
    }

    #[test]
    fn inputs_count_dups_and_gaps_and_keep_first_arrival() {
        let mut d = DsSlow::new(0);
        // inputs 0..3 in order, then a resend of 2..4 and a jump to 7
        d.inputs(100, 1, 2, 0, 3, 0);
        d.inputs(200, 1, 2, 2, 2, 3);
        d.inputs(300, 1, 2, 7, 1, 4);
        assert_eq!(d.arr[1][2], (2, 100));
        assert_eq!(d.arr[1][3], (3, 200));
        assert_eq!(d.arr[1][7], (7, 300));
        let w = d.take(0).unwrap();
        assert_eq!((w.m[1].dup, w.m[1].ooo), (1, 1));
        // refused beyond the window: not recorded
        d.inputs(400, 1, 2, 4 + INPUT_WINDOW, 1, 4);
        assert_eq!(d.arr[1][((4 + INPUT_WINDOW) % ARR_N as u64) as usize].0, u64::MAX);
    }

    #[test]
    fn composed_sets_use_each_members_own_arrival() {
        // two members, L = 2: set n needs input n - 2 of both
        let (mut seq, _start) = Sequencer::open(2, 0b11, 4, &[0, 1], true);
        let mut d = DsSlow::new(0);
        let a = vec![0u8; 4];
        // aid 0 delivers inputs 0 and 1 at t=1000; aid 1 delivers 0 at 41_000 and 1 at 51_000
        d.inputs(1_000, 0, 0, 0, 2, 0);
        let s = seq.add_inputs(0, 0, &[&a, &a]).unwrap();
        d.composed(1_000, &seq, &s);
        assert!(s.is_empty());
        d.inputs(41_000, 1, 1, 0, 1, 0);
        let s = seq.add_inputs(1, 0, &[&a]).unwrap();
        d.composed(41_000, &seq, &s);
        assert_eq!(s.len(), 1);
        d.inputs(51_000, 1, 1, 1, 1, 1);
        let s = seq.add_inputs(1, 1, &[&a]).unwrap();
        d.composed(51_000, &seq, &s);
        assert_eq!(s.len(), 1);
        let w = d.take(0).unwrap();
        // set 2: aid 1 last, 40 ms after aid 0, of which one frame is the
        // normal pace; set 3: aid 1 last again, but only 10 ms after set 2
        // was composed (less than a frame): last, no wait
        assert_eq!(w.m[1].last, 2);
        assert_eq!(w.m[1].wait_us as u64, 41_000 - F);
        assert_eq!(w.m[1].wait_max_us as u64, 41_000 - F);
        assert_eq!(w.m[0].last, 0);
    }

    #[test]
    fn record_is_small_and_complete() {
        let mut w = WinAcc::new(3);
        w.sets = 590;
        for a in 0..8u8 {
            let m = &mut w.m[a as usize];
            m.slot = a;
            m.rtt_n = 600;
            m.rtt_max_us = 312_000;
            m.rtt_h[20] = 600;
            m.last = 152;
            m.wait_us = 4_210_000;
            m.wait_max_us = 260_000;
            m.w1 = 31;
            m.w3 = 9;
            m.dup = 12;
            m.ooo = 7;
            m.stall = 1;
            // rows v2: a host at ~320 datagrams/s for 10 s, 400 of them lost, 12 long waits
            m.rx = 3_200;
            m.span = 3_600;
            m.wl = 12;
        }
        let ev = crate::evlog::Ev::new(1_700_000_000_000, Some("ODA-007".into()), Some(3), "tick_member", w.fields(1, 30, 2, Some(0.987), None));
        let line = ev.line("0a1b2c3d");
        println!("tick_member, 8 members with large values: {} bytes", line.len());
        assert!(line.len() <= crate::evlog::LINE_MAX_MEMBER, "{}", line.len());
        let v: Value = serde_json::from_str(&line).unwrap();
        assert_eq!(v["m"].as_array().unwrap().len(), 8);
        assert_eq!(v["m"][0].as_array().unwrap().len(), MEMBER_COLS.len());
        assert_eq!(v["speed"], json!(0.986));
        assert_eq!(v["dur"], json!(10.0));
    }
}
