//! U3I-7, PLAN §8.1 ruling 53 ("measure, do not act"): the relay measures
//! every running DataSharing session's tick ratio and writes it to the
//! server event log; changing L inside a session stays in the code but is
//! off by default. A child module of `relay` (like `vstation`), so the
//! hooks reach the relay's private state.
//!
//! **Tick ratio.** In lockstep every station ticks once per composed set,
//! so the relay's composition rate is the match clock's rate. A window's
//! ratio is (sets composed) x (one DS frame) / (counted time), where the
//! gaps between two compositions are sorted by [`tick_stats`] with the
//! rules the live raise was tuned with on the real game (`LR_*` in
//! relay.rs): a gap longer than [`LR_GAP_LONG_US`] (200 ms; the game's
//! 36-39-frame peer wait at a round start, or an outage no L <= 9 hides)
//! counts neither way; a gap above 3 frames that no burst follows within
//! [`LR_RELEASE_SETS`] compositions is one of the game's own pauses (a
//! delayed link gives back what it held, a pause gives nothing back) and
//! is not counted either. Every other gap is counted: its excess over one
//! frame is "stall", a gap under [`LR_BURST_US`] is a burst (inputs a held
//! link released together). Only sets that carry records count; the L
//! start sets and the all-absent sets of a raise are not compositions of
//! the stations' inputs.
//!
//! **Event log (on by default, `RelayConfig::tick_log`):** one `tick_ratio`
//! line per 10-s window per running session (windows aligned on the
//! DS_OPEN; a window without any composition is not written, only
//! counted), one `tick_round` line per round boundary (below) with what
//! the round mode would do, and one `tick_match` summary at the DS_CLOSE
//! (min / p10 / mean of the windows with at least 6 s counted, L from the
//! open to the close). The sink caps `tick_ratio` and `tick_round` lines per
//! lobby room on their own (`evlog::TICK_LINES_MAX`), outside the room's
//! general line cap, so a long party session cannot crowd out the rest.
//!
//! **Round boundary.** Between rounds the game stops stepping DataSharing
//! on every station at the same tick (layer-C traces of real games: a
//! 52-frame pause at every battle end, after idle records). The relay sees
//! it as no composition for [`ROUND_GAP_US`] while no received input waits
//! for another member's (`Sequencer::inputs_pending`); a held link always
//! leaves the other members' inputs waiting. A boundary closes a "round"
//! once it holds [`ROUND_MIN_ACTIVE_US`] of counted time (shorter stretches,
//! such as menus between two pauses, join the next round).
//!
//! **Modes (`RelayConfig::l_adapt`, `blt2-server --l-adapt`):**
//! - `off` (default): L stays what the DS_OPEN chose; only measured.
//! - `round`: at a round boundary, one step at most, in either direction,
//!   within the policy's bounds (L = 2..max; default max 5, ruling 92):
//!   up after a round below `l_adapt_up` (0.95) whose window held bursts
//!   (`LR_MIN_BURSTS`; a station that is simply slower than 60 Hz has
//!   none, and more delay would not help it), down after a calm round
//!   (ratio >= `l_adapt_calm`, 0.995, and at most `l_adapt_calm_bursts`,
//!   0, bursts). Up inserts one
//!   all-absent set at the idle newest set (`Sequencer::raise_l`), down
//!   arms `Sequencer::arm_lower` (one idle input per member dropped at the
//!   next set); both only at an idle point, so no key is repeated or lost,
//!   and every station switches at the same set index because the relay
//!   composes the one stream. A verdict that cannot be applied at its
//!   boundary (not idle) waits for the next boundary; the next judged round
//!   replaces it.
//! - `live`: the 21 Oct mid-match raise (ruling 51, superseded by 53), kept
//!   unchanged: `Relay::ds_l_raise` in relay.rs.

use std::collections::VecDeque;

use super::{
    push_ring, LPolicy, Relay, RoomDs, LR_BURST_US, LR_GAP_LONG_US, LR_MIN_ACTIVE_US, LR_MIN_BURSTS, LR_RELEASE_SETS,
};
use crate::dsseq::{self, LowerOutcome};

/// A tick-ratio window of the event log (aligned on the DS_OPEN).
pub const TICK_WINDOW_US: u64 = 10_000_000;
/// A window is evaluated this long after its end, so the compositions
/// after its last gaps (the burst lookahead) are there.
pub const TICK_LOOKAHEAD_US: u64 = 500_000;
/// A logged window's ratio needs this much counted time (else `null`).
pub const TICK_LOG_MIN_ACTIVE_US: u64 = 2_000_000;
/// Composition times kept per session at most (4.5 min at 60 Hz).
pub const COMP_T_MAX: usize = 16_384;
/// Window ratios kept per session for the summary at most.
pub const SUMMARY_MAX: usize = 8_192;
/// A round boundary: no set composed for this long while no received
/// input waits for another member's.
pub const ROUND_GAP_US: u64 = 400_000;
/// A round is judged once it holds this much counted time.
pub const ROUND_MIN_ACTIVE_US: u64 = 8_000_000;

/// The mid-match L change mode (module doc).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LAdapt {
    Off,
    Round,
    Live,
}

impl LAdapt {
    pub fn name(self) -> &'static str {
        match self {
            LAdapt::Off => "off",
            LAdapt::Round => "round",
            LAdapt::Live => "live",
        }
    }

    pub fn parse(s: &str) -> Option<LAdapt> {
        match s {
            "off" => Some(LAdapt::Off),
            "round" => Some(LAdapt::Round),
            "live" => Some(LAdapt::Live),
            _ => None,
        }
    }
}

/// One tick-ratio window ([`tick_stats`]).
#[derive(Clone, Debug, Default)]
pub struct LrWindow {
    pub ratio: f64,
    /// compositions less than [`LR_BURST_US`] after the previous one
    pub bursts: u64,
    pub n: u64,
    pub active_us: u64,
    /// gaps longer than [`LR_GAP_LONG_US`] (count, total), and pauses
    /// (above 3 frames, no release, [`LR_RELEASE_SETS`]): not counted
    pub long_gaps: u64,
    pub long_us: u64,
    pub pauses: u64,
    pub pause_us: u64,
    /// counted gaps: frames beyond one per gap, and the longest gap
    pub stall_frames: f64,
    pub max_gap_us: u64,
    /// counted gaps by length in frames: <= 1.5, <= 3, <= 6, longer
    pub gap_hist: [u64; 4],
}

/// The gaps between consecutive composition `times` (sorted). Counted are
/// the gaps that end in `[from, to)` (`cross`; a gap that began before
/// `from` belongs to the window it ends in) or that begin at or after
/// `from` and end before `to` (`!cross`: the live raise's sliding window,
/// unchanged). The burst lookahead uses every later gap in `times`.
pub fn tick_stats(times: &VecDeque<u64>, from: u64, to: u64, cross: bool) -> LrWindow {
    let frame_us = 1e6 / crate::DS_FRAME_HZ;
    let mut w = LrWindow::default();
    let len = times.len();
    if len < 2 {
        return w;
    }
    // first gap k (times[k] -> times[k + 1]) that can count
    let first = if cross {
        times.partition_point(|t| *t < from).saturating_sub(1)
    } else {
        times.partition_point(|t| *t < from)
    };
    let gap = |k: usize| times[k + 1].saturating_sub(times[k]);
    for k in first..len - 1 {
        let (a, b) = (times[k], times[k + 1]);
        if b >= to {
            break;
        }
        if (cross && b < from) || (!cross && a < from) {
            continue;
        }
        let g = gap(k);
        if g > LR_GAP_LONG_US {
            w.long_gaps += 1;
            w.long_us += g;
            continue;
        }
        let released = (k + 1..len - 1).take(LR_RELEASE_SETS).any(|x| gap(x) < LR_BURST_US);
        if g as f64 > 3.0 * frame_us && !released {
            w.pauses += 1;
            w.pause_us += g;
            continue;
        }
        w.n += 1;
        w.active_us += g;
        if g < LR_BURST_US {
            w.bursts += 1;
        }
        let f = g as f64 / frame_us;
        w.stall_frames += (f - 1.0).max(0.0);
        w.max_gap_us = w.max_gap_us.max(g);
        w.gap_hist[if f <= 1.5 {
            0
        } else if f <= 3.0 {
            1
        } else if f <= 6.0 {
            2
        } else {
            3
        }] += 1;
    }
    if w.active_us > 0 {
        w.ratio = w.n as f64 * frame_us / w.active_us as f64;
    }
    w
}

fn r3(x: f64) -> f64 {
    (x * 1000.0).round() / 1000.0
}

fn r1(x: f64) -> f64 {
    (x * 10.0).round() / 10.0
}

fn frames(us: u64) -> f64 {
    us as f64 * crate::DS_FRAME_HZ / 1e6
}

/// A round's verdict waiting to be applied (round mode).
#[derive(Clone, Debug)]
pub struct Verdict {
    pub up: bool,
    pub round: u32,
    pub ratio: f64,
    pub bursts: u64,
    /// when it was judged (relay clock)
    pub since: u64,
}

/// Measurement and round state of one DataSharing session.
#[derive(Clone, Debug)]
pub struct DsTick {
    pub opened: u64,
    pub l_open: u32,
    /// next window to evaluate: index and start
    pub w_idx: u32,
    pub w_start: u64,
    /// summary: ratios of the windows with >= LR_MIN_ACTIVE_US counted
    pub ratios: Vec<f32>,
    pub windows: u32,
    pub empty: u32,
    pub stall_frames: f64,
    pub max_gap_us: u64,
    pub bursts: u64,
    pub long_gaps: u64,
    pub long_us: u64,
    pub l_min: u32,
    pub l_max: u32,
    /// L changes inside the session: (relay time, new L), oldest first
    pub l_hist: Vec<(u64, u32)>,
    pub raises: u32,
    pub lowers: u32,
    /// rounds: start of the current one, rounds judged
    pub round_since: u64,
    pub rounds: u32,
    /// the current pause of compositions was already looked at
    pub pause_seen: bool,
    /// round mode: a verdict waiting for an idle boundary, and the armed
    /// lowering it led to
    pub verdict: Option<Verdict>,
    pub armed: Option<Verdict>,
}

impl DsTick {
    pub fn new(now: u64, l: u32) -> DsTick {
        DsTick {
            opened: now,
            l_open: l,
            w_idx: 0,
            w_start: now,
            ratios: Vec::new(),
            windows: 0,
            empty: 0,
            stall_frames: 0.0,
            max_gap_us: 0,
            bursts: 0,
            long_gaps: 0,
            long_us: 0,
            l_min: l,
            l_max: l,
            l_hist: Vec::new(),
            raises: 0,
            lowers: 0,
            round_since: now,
            rounds: 0,
            pause_seen: false,
            verdict: None,
            armed: None,
        }
    }

    /// Composition times before this are no longer needed (a window or
    /// round still open, plus the gap that crosses into it).
    pub fn keep_from(&self) -> u64 {
        self.w_start.min(self.round_since).saturating_sub(2_000_000)
    }

    pub fn note_l(&mut self, now: u64, l: u32) {
        self.l_min = self.l_min.min(l);
        self.l_max = self.l_max.max(l);
        if self.l_hist.len() < 1024 {
            self.l_hist.push((now, l));
        }
    }

    /// L in force at relay time `t`.
    pub fn l_at(&self, t: u64) -> u32 {
        self.l_hist.iter().rev().find(|x| x.0 <= t).map_or(self.l_open, |x| x.1)
    }
}

/// Composition-time bookkeeping of [`push_ring`]: only sets with records
/// count; old times go once no window, round or live window needs them.
pub(super) fn note_composed(ds: &mut RoomDs, set: &dsseq::ComposedSet, origin: u64) {
    if set.recv_bitmap == 0 {
        return;
    }
    ds.comp_t.push_back(origin);
    if let Some(sl) = ds.slow.as_deref_mut() {
        sl.set(origin);
    }
    ds.tick.pause_seen = false;
    let keep = ds.tick.keep_from().min(origin.saturating_sub(super::LR_WINDOW_US + 2_000_000));
    while ds.comp_t.len() > COMP_T_MAX || (ds.comp_t.len() > 1 && ds.comp_t.front().map_or(false, |t| *t < keep)) {
        ds.comp_t.pop_front();
    }
}

/// Window summary fields shared by `tick_ratio` (and the counters).
struct WinRec {
    idx: u32,
    t0_s: u64,
    /// L at the window's end
    l: u32,
    w: LrWindow,
    /// SLOWLOG: the window's per-member accumulators, and its length when
    /// it is a partial (last) one
    slow: Option<super::slowlog::WinAcc>,
    part_us: Option<u64>,
}

impl Relay {
    /// After compositions and from `poll`: evaluate the windows that are
    /// due, report an armed lowering's outcome, and look for a round
    /// boundary.
    pub(super) fn ds_tick(&mut self, now: u64, room_id: u32) {
        if !self.cfg.tick_log && self.cfg.l_adapt != super::LAdapt::Round {
            return;
        }
        if self.cfg.tick_log {
            self.ds_tick_windows(now, room_id);
        }
        self.ds_lower_outcome(now, room_id);
        let boundary = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            if ds.tick.pause_seen || ds.seq.is_halted() {
                false
            } else {
                match ds.comp_t.back() {
                    Some(last) if now >= last + ROUND_GAP_US => {
                        if ds.seq.inputs_pending() {
                            false
                        } else {
                            ds.tick.pause_seen = true;
                            true
                        }
                    }
                    _ => false,
                }
            }
        };
        if boundary {
            self.ds_round_boundary(now, room_id);
        }
    }

    /// Evaluate every window that ended at least [`TICK_LOOKAHEAD_US`] ago.
    fn ds_tick_windows(&mut self, now: u64, room_id: u32) {
        let (epoch, recs) = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            let recs = eval_windows(ds, now, false);
            lcap_fold(ds, &recs);
            (ds.epoch, recs)
        };
        self.emit_windows(now, room_id, epoch, recs);
    }

    fn emit_windows(&mut self, now: u64, room_id: u32, epoch: u32, recs: Vec<WinRec>) {
        for mut r in recs {
            let c = &mut self.counters.tick;
            c.logged += 1;
            if r.w.active_us >= LR_MIN_ACTIVE_US {
                c.windows += 1;
                c.ratio_last = r.w.ratio;
                c.ratio_min = if c.windows == 1 { r.w.ratio } else { c.ratio_min.min(r.w.ratio) };
                if r.w.ratio < 0.95 {
                    c.below95 += 1;
                }
            }
            let l = r.l;
            self.log(|| format!("room {} L={} tick_ratio window {} {:?}", room_id, l, r.idx, r.w));
            // B9: a full window feeds the slow marks (a partial last one does not)
            if self.cfg.slow_mark && r.part_us.is_none() {
                let ratio = (r.w.active_us >= LR_MIN_ACTIVE_US).then_some(r.w.ratio);
                let wait: [u64; 8] = std::array::from_fn(|a| r.slow.as_ref().map_or(0, |s| s.m[a].wait_us));
                self.slow_mark_window(room_id, ratio, wait);
            }
            if self.cfg.evlog {
                let ratio = (r.w.active_us >= TICK_LOG_MIN_ACTIVE_US).then(|| r3(r.w.ratio));
                self.ev(
                    now,
                    room_id,
                    "tick_ratio",
                    vec![
                        ("ds", epoch.into()),
                        ("w", r.idx.into()),
                        ("t0", r.t0_s.into()),
                        ("ratio", ratio.into()),
                        ("l", l.into()),
                        ("sets", r.w.n.into()),
                        ("act", r1(r.w.active_us as f64 / 1e6).into()),
                        ("stall", (r.w.stall_frames.round() as u64).into()),
                        ("max_stall", r1(frames(r.w.max_gap_us)).into()),
                        ("bursts", r.w.bursts.into()),
                        ("pauses", r.w.pauses.into()),
                        ("long", r.w.long_gaps.into()),
                        ("long_ms", (r.w.long_us / 1000).into()),
                    ],
                );
                if let Some(acc) = r.slow.take() {
                    let f = acc.fields(epoch, r.t0_s, l, ratio, r.part_us);
                    self.ev(now, room_id, "tick_member", f);
                }
            }
        }
    }

    /// The DS_CLOSE of a session (already taken out of its room): its last
    /// windows, the last one partial, and the `tick_match` summary.
    pub(super) fn ds_tick_close(&mut self, now: u64, room_id: u32, ds: &mut RoomDs) {
        if !self.cfg.tick_log {
            return;
        }
        let recs = eval_windows(ds, now, true);
        lcap_fold(ds, &recs);
        self.emit_windows(now, room_id, ds.epoch, recs);
        let t = &ds.tick;
        let mut v: Vec<f32> = t.ratios.clone();
        v.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let (min, p10, mean) = if v.is_empty() {
            (None, None, None)
        } else {
            let p10 = v[((v.len() - 1) as f64 * 0.1).floor() as usize] as f64;
            let mean = v.iter().map(|x| *x as f64).sum::<f64>() / v.len() as f64;
            (Some(r3(v[0] as f64)), Some(r3(p10)), Some(r3(mean)))
        };
        let below95 = v.iter().filter(|x| **x < 0.95).count();
        let below98 = v.iter().filter(|x| **x < 0.98).count();
        self.counters.tick.matches += 1;
        if self.cfg.evlog {
            let f = vec![
                ("ds", ds.epoch.into()),
                ("secs", (now.saturating_sub(t.opened) / 1_000_000).into()),
                ("windows", t.windows.into()),
                ("judged", (v.len() as u64).into()),
                ("min", min.into()),
                ("p10", p10.into()),
                ("mean", mean.into()),
                ("below95", (below95 as u64).into()),
                ("below98", (below98 as u64).into()),
                ("l_open", t.l_open.into()),
                ("l_min", t.l_min.into()),
                ("l_max", t.l_max.into()),
                ("l_last", ds.seq.l.into()),
                ("raises", t.raises.into()),
                ("lowers", t.lowers.into()),
                ("rounds", t.rounds.into()),
                ("stall", (t.stall_frames.round() as u64).into()),
                ("max_stall", r1(frames(t.max_gap_us)).into()),
                ("bursts", t.bursts.into()),
                ("long", t.long_gaps.into()),
                ("long_ms", (t.long_us / 1000).into()),
            ];
            self.ev(now, room_id, "tick_match", f);
        }
    }

    /// A round boundary (module doc): judge the round, log it, and in the
    /// round mode apply the verdict that waits (one step at most).
    fn ds_round_boundary(&mut self, now: u64, room_id: u32) {
        let (min, max, auto) = match self.l_policy_for(room_id) {
            LPolicy::Auto { min, max, .. } => (min, max.min(dsseq::L_MAX), true),
            LPolicy::Fixed(_) => (dsseq::L_MIN, dsseq::L_MAX, false),
        };
        let round_mode = self.cfg.l_adapt == super::LAdapt::Round && auto;
        let (up_r, calm_r, calm_b) = (self.cfg.l_adapt_up, self.cfg.l_adapt_calm, self.cfg.l_adapt_calm_bursts);
        let judged = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            if ds.seq.data_len != dsseq::K1_RECORD_LEN {
                return;
            }
            let w = tick_stats(&ds.comp_t, ds.tick.round_since, now, true);
            if w.active_us >= ROUND_MIN_ACTIVE_US {
                let l = ds.seq.l;
                let verdict = if w.ratio < up_r && w.bursts >= LR_MIN_BURSTS && l < max {
                    "up"
                } else if w.ratio >= calm_r && w.bursts <= calm_b && l > min {
                    "down"
                } else {
                    "stay"
                };
                ds.tick.rounds += 1;
                let secs = now.saturating_sub(ds.tick.round_since) as f64 / 1e6;
                ds.tick.round_since = now;
                let r = ds.tick.rounds;
                if round_mode {
                    ds.tick.verdict = (verdict != "stay").then(|| Verdict { up: verdict == "up", round: r, ratio: w.ratio, bursts: w.bursts, since: now });
                }
                Some((ds.epoch, r, secs, w, l, verdict))
            } else {
                None
            }
        };
        if let Some((epoch, r, secs, w, l, verdict)) = judged {
            self.counters.tick.rounds += 1;
            match verdict {
                "up" => self.counters.l_adapt.round_up += 1,
                "down" => self.counters.l_adapt.round_down += 1,
                _ => {}
            }
            self.log(|| format!("room {} round {} L={} ratio {:.3} -> {} {:?}", room_id, r, l, w.ratio, verdict, w));
            if self.cfg.tick_log && self.cfg.evlog {
                self.ev(
                    now,
                    room_id,
                    "tick_round",
                    vec![
                        ("ds", epoch.into()),
                        ("r", r.into()),
                        ("secs", r1(secs).into()),
                        ("act", r1(w.active_us as f64 / 1e6).into()),
                        ("ratio", r3(w.ratio).into()),
                        ("bursts", w.bursts.into()),
                        ("stall", (w.stall_frames.round() as u64).into()),
                        ("l", l.into()),
                        ("verdict", verdict.into()),
                        ("mode", self.cfg.l_adapt.name().into()),
                    ],
                );
            }
        }
        if round_mode {
            self.ds_round_apply(now, room_id);
        }
    }

    /// Round mode: apply the waiting verdict at this boundary if the newest
    /// set is an idle point (up: one all-absent set; down: arm the
    /// lowering of the next set).
    fn ds_round_apply(&mut self, now: u64, room_id: u32) {
        enum Done {
            Raised { from: u32, to: u32, n: u64, nsets: usize, v: Verdict },
            Armed,
            Refused,
        }
        let (epoch, done) = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            if ds.tick.armed.is_some() {
                return;
            }
            let Some(v) = ds.tick.verdict.clone() else {
                return;
            };
            let from = ds.seq.l;
            let done = if v.up {
                match ds.seq.raise_l(1) {
                    Ok(sets) => {
                        let first = sets.first().map_or(0, |x| x.n);
                        for set in &sets {
                            push_ring(ds, set, now);
                        }
                        ds.tick.verdict = None;
                        ds.tick.raises += 1;
                        ds.tick.note_l(now, ds.seq.l);
                        Done::Raised { from, to: ds.seq.l, n: first, nsets: sets.len(), v }
                    }
                    Err(_) => Done::Refused,
                }
            } else {
                match ds.seq.arm_lower() {
                    Ok(_) => {
                        ds.tick.verdict = None;
                        ds.tick.armed = Some(v);
                        Done::Armed
                    }
                    Err(_) => Done::Refused,
                }
            };
            (ds.epoch, done)
        };
        match done {
            Done::Refused => self.counters.l_adapt.not_idle += 1,
            Done::Armed => self.counters.l_adapt.armed += 1,
            Done::Raised { from, to, n, nsets, v } => {
                let c = &mut self.counters;
                c.ds_sets_composed += nsets as u64;
                c.l_adapt.raises += 1;
                c.l_adapt.sets += (to - from) as u64;
                c.l_adapt.l_last = to;
                c.auto_l_last = to;
                let sids = self.rooms[&room_id].sessions();
                for x in sids {
                    if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                        sd.scan_needed = true;
                    }
                }
                let why = format!("round {}: ratio {:.3} < {} with {} bursts", v.round, v.ratio, self.cfg.l_adapt_up, v.bursts);
                self.l_change_log(now, room_id, epoch, "round", from, to, n, &v, &why);
            }
        }
    }

    /// Round mode: the result of an armed lowering, once its set was
    /// composed.
    fn ds_lower_outcome(&mut self, now: u64, room_id: u32) {
        let (epoch, out, v) = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            let Some(out) = ds.seq.take_lower_outcome() else {
                return;
            };
            let v = ds.tick.armed.take();
            if let LowerOutcome::Done { to, .. } = out {
                ds.tick.lowers += 1;
                ds.tick.note_l(now, to);
            } else if let Some(v) = v.clone() {
                // not idle after all: the verdict waits for the next
                // boundary, unless a newer round was judged meanwhile
                if v.round == ds.tick.rounds && ds.tick.verdict.is_none() {
                    ds.tick.verdict = Some(v);
                }
            }
            (ds.epoch, out, v)
        };
        match out {
            LowerOutcome::Cancelled { .. } => self.counters.l_adapt.lower_cancelled += 1,
            LowerOutcome::Done { n, from, to, dropped } => {
                let c = &mut self.counters;
                c.l_adapt.lowers += 1;
                c.l_adapt.dropped += dropped as u64;
                c.l_adapt.l_last = to;
                c.auto_l_last = to;
                let v = v.unwrap_or(Verdict { up: false, round: 0, ratio: 0.0, bursts: 0, since: now });
                let why = format!(
                    "round {}: ratio {:.3} >= {} with {} bursts; {} idle inputs dropped",
                    v.round, v.ratio, self.cfg.l_adapt_calm, v.bursts, dropped
                );
                self.l_change_log(now, room_id, epoch, "round", from, to, n, &v, &why);
            }
        }
    }

    /// `l_change` (event log) and the relay log line of an applied change.
    #[allow(clippy::too_many_arguments)]
    pub(super) fn l_change_log(&mut self, now: u64, room_id: u32, epoch: u32, mode: &'static str, from: u32, to: u32, n: u64, v: &Verdict, why: &str) {
        let wait_ms = now.saturating_sub(v.since) as f64 / 1000.0;
        eprintln!(
            "[relay] room {} DataSharing L {} -> {} inside the session ({}) at set {}: {} (waited {:.0} ms for an idle point)",
            room_id, from, to, mode, n, why, wait_ms
        );
        if self.cfg.evlog {
            self.ev(
                now,
                room_id,
                "l_change",
                vec![
                    ("ds", epoch.into()),
                    ("mode", mode.into()),
                    ("from", from.into()),
                    ("to", to.into()),
                    ("n", n.into()),
                    ("ratio", r3(v.ratio).into()),
                    ("bursts", v.bursts.into()),
                    ("wait_ms", (wait_ms.round() as u64).into()),
                    ("why", crate::evlog::cut_chars(why, crate::evlog::WHY_MAX).into()),
                ],
            );
        }
    }
}

/// v3.1 B10: the evaluated windows into the match summary's accumulator
/// (`relay_lcap`; judged as the `tick_match` summary's ratios).
fn lcap_fold(ds: &mut RoomDs, recs: &[WinRec]) {
    let Some(acc) = ds.lcap.as_deref_mut() else {
        return;
    };
    for r in recs {
        let waits: Vec<(u8, u64, u32, u32)> = r.slow.as_ref().map_or_else(Vec::new, |w| {
            w.m.iter().filter(|m| m.slot < 8).map(|m| (m.slot, m.wait_us, m.w1, m.w3)).collect()
        });
        acc.window(r.w.active_us >= LR_MIN_ACTIVE_US, r.w.ratio, &waits);
    }
}

/// The windows of `ds` that are due at `now` (all of them, the last one
/// partial, when `closing`), with the session's summary updated.
fn eval_windows(ds: &mut RoomDs, now: u64, closing: bool) -> Vec<WinRec> {
    let mut recs = Vec::new();
    loop {
        let start = ds.tick.w_start;
        let end = start + TICK_WINDOW_US;
        let due = now >= end + TICK_LOOKAHEAD_US;
        if !due && !(closing && now > start) {
            break;
        }
        let w = tick_stats(&ds.comp_t, start, if due { end } else { end.min(now + 1) }, true);
        ds.tick.w_idx += 1;
        ds.tick.w_start = end;
        let slow = ds.slow.as_deref_mut().and_then(|s| s.take(ds.tick.w_idx - 1));
        if w.n == 0 && w.long_gaps == 0 && w.pauses == 0 {
            ds.tick.empty += 1;
        } else {
            let t = &mut ds.tick;
            t.windows += 1;
            t.stall_frames += w.stall_frames;
            t.max_gap_us = t.max_gap_us.max(w.max_gap_us);
            t.bursts += w.bursts;
            t.long_gaps += w.long_gaps;
            t.long_us += w.long_us;
            if w.active_us >= LR_MIN_ACTIVE_US && t.ratios.len() < SUMMARY_MAX {
                t.ratios.push(w.ratio as f32);
            }
            let l = t.l_at(if due { end } else { now });
            recs.push(WinRec {
                idx: t.w_idx - 1,
                t0_s: start.saturating_sub(t.opened) / 1_000_000,
                l,
                w,
                slow,
                part_us: (!due).then(|| now.saturating_sub(start)),
            });
        }
        if !due {
            break;
        }
    }
    recs
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dq(v: &[u64]) -> VecDeque<u64> {
        v.iter().copied().collect()
    }

    /// 60 Hz compositions: ratio 1; a 5-frame stall released by a burst is
    /// counted (stall ~4 frames, one burst); a 9-frame pause with no burst
    /// after it, and a 300 ms gap, are not.
    #[test]
    fn tick_stats_rules() {
        let f = (1e6 / crate::DS_FRAME_HZ) as u64;
        let mut t = Vec::new();
        let mut x = 1_000_000u64;
        for _ in 0..100 {
            t.push(x);
            x += f;
        }
        let w = tick_stats(&dq(&t), 0, u64::MAX, true);
        assert_eq!(w.n, 99);
        assert!((w.ratio - 1.0).abs() < 0.01, "{:?}", w);
        assert_eq!((w.bursts, w.pauses, w.long_gaps), (0, 0, 0));
        // a held link: 5 frames of nothing, then two sets at once
        x += 4 * f;
        t.push(x);
        t.push(x + 500);
        x += f;
        for _ in 0..20 {
            t.push(x);
            x += f;
        }
        // the game's pause: 9 frames, nothing given back
        x += 8 * f;
        for _ in 0..20 {
            t.push(x);
            x += f;
        }
        // an outage beyond any L
        x += 300_000;
        for _ in 0..20 {
            t.push(x);
            x += f;
        }
        let w = tick_stats(&dq(&t), 0, u64::MAX, true);
        assert_eq!((w.bursts, w.pauses, w.long_gaps), (1, 1, 1), "{:?}", w);
        assert!(w.stall_frames > 3.5 && w.stall_frames < 5.0, "{:?}", w);
        assert!(w.ratio < 0.99 && w.ratio > 0.95, "{:?}", w);
        assert!(frames(w.max_gap_us) > 4.5);
        // cross: the gap that ends in the window counts there
        let a = tick_stats(&dq(&t), t[50], u64::MAX, true);
        let b = tick_stats(&dq(&t), t[50], u64::MAX, false);
        assert_eq!(a.n, b.n + 1);
        let w0 = tick_stats(&dq(&t), 0, t[50], true);
        assert_eq!(w0.n + a.n, w.n, "aligned windows add up");
    }
}
