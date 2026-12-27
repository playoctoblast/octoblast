//! B15 late fill, the relay side (PLAN §8.1 ruling 103, "Geç kalanı
//! bekleme"; `docs/v31/w1_B15_design.md` §2.1): a child module of the relay
//! (like `vstation` and `ladapt`), so the hooks in `relay.rs` stay one line
//! each. Behind [`super::RelayConfig::late_fill`] (`blt2-server --late-fill
//! on|off`, default off): with it off no hook does anything and the relay is
//! byte-identical to the one before B15.
//!
//! **The deadline ("Slack").** Per room the relay keeps a clock for every set
//! that has at least one input: the arrival of its first input and the
//! earliest *need-by* time of the stations whose input is there. Station s,
//! whose input of set n arrived at a_s, consumes set n about L*F after it
//! consumed the set that produced that input, so set n must leave the relay
//! by `a_s + L*F - rtt_s` or s stalls (rtt_s = the relay link's `srtt +
//! k rttvar`, k = 2 (`--late-rtt-k`); a station whose estimate is above L*F adds no need-by: it
//! cannot be served in time anyway). The set closes at
//!
//! `D(n) = max(min need-by + margin, first input + 1 ms)` (margin -5 ms)
//!
//! with substitutes for the members still missing
//! ([`crate::dsseq::Sequencer::close_late`]), which stalls nobody who is on
//! time. No input of set n means no clock: the room waits, as today. A
//! refusal (message or barrier in the set, a missing station touching or
//! stale, ...) leaves the set waiting for its inputs, as today; long silence
//! still goes to the K1 statue path. The relay checks the clocks after every
//! DS_INPUT and in every `poll` (the server loop wakes at least every
//! `tick_us`, 1 ms, while sessions exist).
//!
//! **Event log**: one `late_fill` record per DataSharing session at its
//! close (sets filled, substitutes, late inputs, carried presses, waits by
//! reason, and per member: slot, aid, substitutes, late inputs, carried
//! presses, the longest substituted run), and while it runs a
//! `late_fill_w` record every [`LATE_WINDOW_US`] (10 s) with the same
//! session totals so far (a match the relay never sees closed still leaves
//! its numbers). The relay counters follow the sequencer's totals live.
//!
//! **NET-L (3.5) `--late-log v2`** ([`super::RelayConfig::late_log_v2`],
//! L26-3 / options O8 + O9): the same records as `late_fill2` /
//! `late_fill_w2`, with the member rows as arrays ([`MEMBER_COLS_V2`],
//! `"mv":2`) so eight members fit a 1024-byte line (the v1
//! objects passed 512 bytes with four players and were written as
//! `"cut":true`), plus per member the substitutes, their key age and how
//! late the real inputs came: of the window in `late_fill_w2`, of the
//! session in `late_fill2`. `late_fill_w2` counts under `tick_member`'s
//! per-room cap instead of the general one.

use std::collections::BTreeMap;

use super::{push_ring, Relay, RoomDs};
use crate::proto::wire::role;
use crate::dsseq::late::LateRefusal;

/// The deadline's margin (design §2.1, -5 ms: 0 lets jitter stall on-time
/// stations).
pub const LATE_MARGIN_US_DEFAULT: i64 = -5_000;
/// Never earlier than this after the set's first input (inputs that arrive
/// together are all in).
pub const LATE_FLOOR_US: u64 = 1_000;
/// The RTT estimate of a station: srtt + k * rttvar of its relay link (design
/// §2.1: never a low quantile; biased low slows the room).
pub const LATE_RTT_K_DEFAULT: f64 = 2.0;
/// The `late_fill_w` event-log period.
pub const LATE_WINDOW_US: u64 = 10_000_000;
/// NET-L `--late-log v2`: the member row of `late_fill2` / `late_fill_w2`.
/// `sub`, `age50`, `age_max` (inputs = frames), `lat50`, `lat90` (ms) and
/// `lat_n` cover the window (`late_fill_w2`) or the session (`late_fill2`):
/// the substitutes, their key age, and how long after its set was closed
/// each substituted real input arrived (`lat_n` of them; 4-ms buckets,
/// the last one 1020 ms and more; null without a sample).
pub const MEMBER_COLS_V2: &[&str] =
    &["slot", "aid", "subst", "late", "carried", "run_max", "sub", "age50", "age_max", "lat50", "lat90", "lat_n"];
/// Lateness histogram buckets (4 ms each).
const LAT_BUCKETS: usize = 256;
const LAT_BUCKET_US: u64 = 4_000;
/// Closed sets remembered for the lateness of their late inputs (beyond
/// this many sets back the sequencer refuses the input anyway).
const CLOSED_KEEP: u64 = 2 * crate::dsseq::INPUT_WINDOW;

/// Relay-wide late-fill counters (absent from the stats while all 0).
#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct LateCounters {
    /// DataSharing sessions with late fill, closed
    pub sessions: u64,
    pub sets_filled: u64,
    pub substituted: u64,
    pub late_inputs: u64,
    pub carried: u64,
    /// sets whose deadline passed but which waited (one per set and reason)
    pub waits_set_busy: u64,
    pub waits_not_idle: u64,
    pub waits_stale: u64,
    pub waits_no_record: u64,
}

impl LateCounters {
    pub fn is_zero(&self) -> bool {
        self.sessions == 0
            && self.sets_filled == 0
            && self.substituted == 0
            && self.late_inputs == 0
            && self.carried == 0
            && self.waits_set_busy == 0
            && self.waits_not_idle == 0
            && self.waits_stale == 0
            && self.waits_no_record == 0
    }
}

#[derive(Clone, Copy, Debug)]
struct SetClock {
    first: u64,
    need: Option<u64>,
}

/// The per-room clocks of the open sets (empty with late fill off).
#[derive(Clone, Debug, Default)]
pub struct RoomLate {
    clocks: BTreeMap<u64, SetClock>,
    /// the set whose wait was counted last (one count per set)
    waited: Option<u64>,
    /// waits of this session by reason (event log)
    waits: BTreeMap<&'static str, u64>,
    /// the sequencer's totals already added to the relay counters
    synced: crate::dsseq::late::LateStats,
    /// when the next `late_fill_w` record is due (0: not yet scheduled)
    next_w: u64,
    windows: u32,
    /// NET-L v2 log only (empty otherwise): the sets closed with
    /// substitutes (set, close time, aids still awaited), the lateness
    /// histograms per aid (session), and the counters at the last window
    closed: std::collections::VecDeque<(u64, u64, u8)>,
    lat: Vec<[u32; LAT_BUCKETS]>,
    snap: Vec<Snap>,
}

/// NET-L v2: one member's cumulative counters at the last window record.
#[derive(Clone, Debug)]
struct Snap {
    subst: u64,
    age: [u32; crate::dsseq::late::AGE_BUCKETS],
    lat: [u32; LAT_BUCKETS],
}

impl Default for Snap {
    fn default() -> Self {
        Snap { subst: 0, age: [0; crate::dsseq::late::AGE_BUCKETS], lat: [0; LAT_BUCKETS] }
    }
}

/// The p-quantile bucket of a histogram (None when empty).
fn hist_q<const N: usize>(h: &[u32; N], p: f64) -> Option<usize> {
    let tot: u64 = h.iter().map(|&x| x as u64).sum();
    if tot == 0 {
        return None;
    }
    let want = ((tot as f64) * p).ceil().max(1.0) as u64;
    let mut acc = 0u64;
    for (i, &x) in h.iter().enumerate() {
        acc += x as u64;
        if acc >= want {
            return Some(i);
        }
    }
    Some(N - 1)
}

fn hist_diff<const N: usize>(a: &[u32; N], b: &[u32; N]) -> [u32; N] {
    std::array::from_fn(|i| a[i].saturating_sub(b[i]))
}

/// NET-L2: a set is not closed with substitutes while a member's oldest unacked set is this many sets from falling out of
/// the resend ring (`dsseq::RESEND_WINDOW`, 64): 8 sets of room for a burst that one late input composes at once.
const LATE_RING_GUARD: u64 = 8;

impl RoomLate {
    /// The deadline of set `n`, if it has one.
    fn deadline(&self, n: u64, margin_us: i64) -> Option<u64> {
        let c = self.clocks.get(&n)?;
        let need = c.need?;
        let d = (need as i64 + margin_us).max(0) as u64;
        Some(d.max(c.first + LATE_FLOOR_US))
    }
}

impl Relay {
    /// After a DS_INPUT of `aid` (inputs `first_i ..+count`): note the
    /// arrivals of the sets still open, then close what is due.
    pub(super) fn lf_input(&mut self, now: u64, room_id: u32, sid: u64, aid: u8, first_i: u64, count: u64) {
        let k = self.cfg.late_rtt_k;
        let est = self
            .sessions
            .get(&sid)
            .filter(|s| s.link.rtt.has_samples())
            .map(|s| s.link.rtt.srtt_us() + (k * s.link.rtt.rttvar_us() as f64) as u64);
        {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            if !ds.seq.late_enabled() || ds.seq.is_halted() {
                return;
            }
            let Some((_, j)) = ds.seq.member_kj(aid) else {
                return;
            };
            if ds.late.next_w == 0 {
                ds.late.next_w = now + LATE_WINDOW_US;
            }
            let lf_us = ds.seq.l as u64 * crate::FRAME_US;
            let next = ds.seq.next_n();
            let horizon = next + crate::dsseq::INPUT_WINDOW + ds.seq.l as u64;
            let v2 = self.cfg.late_log_v2;
            for i in first_i..first_i + count {
                let n = j + i;
                if v2 && n < next {
                    Self::lf_note_late(&mut ds.late, now, aid, n);
                }
                if n < next || n > horizon {
                    continue;
                }
                let c = ds.late.clocks.entry(n).or_insert(SetClock { first: now, need: None });
                if let Some(e) = est.filter(|e| *e <= lf_us) {
                    let need = now + lf_us - e;
                    c.need = Some(c.need.map_or(need, |x| x.min(need)));
                }
            }
        }
        self.lf_try_close(now, room_id);
    }

    /// Close every set of `room_id` whose deadline has passed, in order.
    pub(super) fn lf_try_close(&mut self, now: u64, room_id: u32) {
        let margin = self.cfg.late_margin_us;
        let mut composed = 0usize;
        let sids: Vec<u64> = self.rooms.get(&room_id).map(|r| r.sessions()).unwrap_or_default();
        loop {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                break;
            };
            if !ds.seq.late_enabled() || ds.seq.is_halted() {
                break;
            }
            let n = ds.seq.next_n();
            while ds.late.clocks.first_key_value().map_or(false, |(k, _)| *k < n) {
                ds.late.clocks.pop_first();
            }
            match ds.late.deadline(n, margin) {
                Some(d) if d <= now => {}
                _ => break,
            }
            // NET-L2: the set ring keeps only RESEND_WINDOW sets. A member whose set acks stopped (a full silence) must
            // never fall out of it, or the relay halts the match ("window_overrun") instead of waiting: with a staleness
            // cap near the window (`--late-stale 60` + L + the ack lag) it did. Past the guard the set waits, as at the cap.
            let lag = sids
                .iter()
                .filter_map(|x| self.sessions.get(x))
                .filter_map(|s| s.ds.as_ref())
                .filter(|d| d.epoch == ds.epoch)
                .map(|d| n.saturating_sub(d.ack_next.max(d.k)))
                .max()
                .unwrap_or(0);
            let before: Option<[u64; 8]> = self
                .cfg
                .late_log_v2
                .then(|| std::array::from_fn(|a| ds.seq.late_member(a as u8).map_or(0, |m| m.substituted)));
            let closed = if lag >= crate::dsseq::RESEND_WINDOW - LATE_RING_GUARD { Err(LateRefusal::Stale) } else { ds.seq.close_late() };
            match closed {
                Ok((sets, _)) => {
                    if let Some(b) = before {
                        let mut mask = 0u8;
                        for a in 0..8u8 {
                            if ds.seq.late_member(a).map_or(0, |m| m.substituted) > b[a as usize] {
                                mask |= 1 << a;
                            }
                        }
                        if mask != 0 {
                            ds.late.closed.push_back((n, now, mask));
                            while ds.late.closed.front().map_or(false, |x| x.0 + CLOSED_KEEP < n) {
                                ds.late.closed.pop_front();
                            }
                        }
                    }
                    if sets.is_empty() {
                        break;
                    }
                    composed += sets.len();
                    for set in &sets {
                        push_ring(ds, set, now);
                    }
                }
                Err(LateRefusal::Complete) | Err(LateRefusal::NoRealInput) => break,
                Err(r) => {
                    if ds.late.waited != Some(n) {
                        ds.late.waited = Some(n);
                        *ds.late.waits.entry(r.name()).or_insert(0) += 1;
                        let c = &mut self.counters.late_fill;
                        match r {
                            LateRefusal::SetBusy => c.waits_set_busy += 1,
                            LateRefusal::NotIdle => c.waits_not_idle += 1,
                            LateRefusal::Stale => c.waits_stale += 1,
                            LateRefusal::NoRecord => c.waits_no_record += 1,
                            _ => {}
                        }
                    }
                    break;
                }
            }
        }
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            Self::lf_sync(&mut self.counters.late_fill, ds);
        }
        if composed > 0 {
            self.counters.ds_sets_composed += composed as u64;
            let sids = self.rooms[&room_id].sessions();
            for x in sids {
                if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                    sd.scan_needed = true;
                }
            }
        }
    }

    /// From `poll`: deadlines that pass while no datagram arrives.
    pub(super) fn lf_poll(&mut self, now: u64) {
        let margin = self.cfg.late_margin_us;
        let due: Vec<u32> = self
            .rooms
            .iter()
            .filter_map(|(id, r)| {
                let ds = r.ds.as_ref()?;
                let n = ds.seq.next_n();
                (ds.late.waited != Some(n) && ds.late.deadline(n, margin).map_or(false, |d| d <= now)).then_some(*id)
            })
            .collect();
        for rid in due {
            self.lf_try_close(now, rid);
        }
        if self.cfg.evlog {
            self.lf_windows(now);
        }
    }

    /// Add what the sequencer counted since the last call to the relay
    /// counters (live, so `--stats-json` shows a running match).
    fn lf_sync(c: &mut LateCounters, ds: &mut RoomDs) {
        let Some(st) = ds.seq.late_stats() else {
            return;
        };
        let s = &mut ds.late.synced;
        c.sets_filled += st.sets_filled - s.sets_filled;
        c.substituted += st.substituted - s.substituted;
        c.late_inputs += st.late_inputs - s.late_inputs;
        c.carried += st.carried - s.carried;
        *s = st.clone();
    }

    /// The session's totals and per-member counters as event-log fields.
    fn lf_fields(&self, room_id: u32, ds: &RoomDs) -> Vec<(&'static str, serde_json::Value)> {
        let st = ds.seq.late_stats().cloned().unwrap_or_default();
        let mut members = Vec::new();
        for aid in 0..8u8 {
            let Some(m) = ds.seq.late_member(aid) else {
                continue;
            };
            if ds.seq.member_kj(aid).is_none() {
                continue;
            }
            let slot = self.rooms.get(&room_id).and_then(|r| {
                if aid == 0 {
                    (0..8).find(|&s| r.slot_role[s] == Some(role::PARENT)).map(|s| s as u8)
                } else {
                    r.assoc[aid as usize].as_ref().map(|a| a.slot)
                }
            });
            members.push(serde_json::json!({
                "slot": slot,
                "aid": aid,
                "subst": m.substituted,
                "late": m.late_inputs,
                "carried": m.carried,
                "run_max": m.run_max,
            }));
        }
        let waits: serde_json::Map<String, serde_json::Value> =
            ds.late.waits.iter().map(|(k, v)| (k.to_string(), (*v).into())).collect();
        vec![
            ("ds", ds.epoch.into()),
            ("sets", st.sets_filled.into()),
            ("subst", st.substituted.into()),
            ("late", st.late_inputs.into()),
            ("carried", st.carried.into()),
            ("carry_unknown", st.carry_unknown.into()),
            ("waits", serde_json::Value::Object(waits)),
            ("members", serde_json::Value::Array(members)),
        ]
    }

    /// NET-L v2: the real input of set `n` of `aid` arrived after its set
    /// closed with a substitute for it: its lateness (once per input).
    fn lf_note_late(late: &mut RoomLate, now: u64, aid: u8, n: u64) {
        if aid >= 8 {
            return;
        }
        let Ok(k) = late.closed.binary_search_by_key(&n, |x| x.0) else {
            return;
        };
        let e = &mut late.closed[k];
        if e.2 & (1 << aid) == 0 {
            return;
        }
        e.2 &= !(1 << aid);
        let b = ((now.saturating_sub(e.1) / LAT_BUCKET_US) as usize).min(LAT_BUCKETS - 1);
        if late.lat.len() < 8 {
            late.lat.resize(8, [0; LAT_BUCKETS]);
        }
        late.lat[aid as usize][b] = late.lat[aid as usize][b].saturating_add(1);
    }

    /// NET-L v2: the fields of `late_fill2` (`window` false: session
    /// columns) or `late_fill_w2` (`window` true: the columns since the last
    /// window, which it then remembers).
    fn lf_fields_v2(&self, room_id: u32, ds: &RoomDs, window: bool) -> Vec<(&'static str, serde_json::Value)> {
        let mut rows = Vec::new();
        let (st, waits, epoch) = {
            let Some(r) = self.rooms.get(&room_id) else {
                return Vec::new();
            };
            for aid in 0..8u8 {
                let Some(m) = ds.seq.late_member(aid) else {
                    continue;
                };
                if ds.seq.member_kj(aid).is_none() {
                    continue;
                }
                let slot = if aid == 0 {
                    (0..8).find(|&s| r.slot_role[s] == Some(role::PARENT)).map(|s| s as u8)
                } else {
                    r.assoc[aid as usize].as_ref().map(|a| a.slot)
                };
                let lat = ds.late.lat.get(aid as usize).copied().unwrap_or([0; LAT_BUCKETS]);
                let snap = ds.late.snap.get(aid as usize).cloned().unwrap_or_default();
                let (sub, age, lat) = if window {
                    (m.substituted.saturating_sub(snap.subst), hist_diff(&m.age_hist, &snap.age), hist_diff(&lat, &snap.lat))
                } else {
                    (m.substituted, m.age_hist, lat)
                };
                let lat_n: u64 = lat.iter().map(|&x| x as u64).sum();
                let ms = |q: Option<usize>| q.map(|b| serde_json::Value::from(b as u64 * LAT_BUCKET_US / 1000));
                rows.push(serde_json::json!([
                    slot,
                    aid,
                    m.substituted,
                    m.late_inputs,
                    m.carried,
                    m.run_max,
                    sub,
                    hist_q(&age, 0.5),
                    age.iter().rposition(|&x| x > 0),
                    ms(hist_q(&lat, 0.5)),
                    ms(hist_q(&lat, 0.9)),
                    lat_n,
                ]));
            }
            let waits: serde_json::Map<String, serde_json::Value> =
                ds.late.waits.iter().map(|(k, v)| (k.to_string(), (*v).into())).collect();
            (ds.seq.late_stats().cloned().unwrap_or_default(), waits, ds.epoch)
        };
        vec![
            ("ds", epoch.into()),
            ("sets", st.sets_filled.into()),
            ("subst", st.substituted.into()),
            ("late", st.late_inputs.into()),
            ("carried", st.carried.into()),
            ("carry_unknown", st.carry_unknown.into()),
            ("waits", serde_json::Value::Object(waits)),
            ("mv", 2.into()),
            ("m", serde_json::Value::Array(rows)),
        ]
    }

    /// NET-L v2: remember the counters a `late_fill_w2` record just covered.
    fn lf_snap(ds: &mut RoomDs) {
        let mut snap = Vec::with_capacity(8);
        for aid in 0..8u8 {
            let (subst, age) =
                ds.seq.late_member(aid).map_or((0, [0; crate::dsseq::late::AGE_BUCKETS]), |m| (m.substituted, m.age_hist));
            let lat = ds.late.lat.get(aid as usize).copied().unwrap_or([0; LAT_BUCKETS]);
            snap.push(Snap { subst, age, lat });
        }
        ds.late.snap = snap;
    }

    /// From `poll`: the running sessions' `late_fill_w` records.
    fn lf_windows(&mut self, now: u64) {
        let due: Vec<u32> = self
            .rooms
            .iter()
            .filter_map(|(id, r)| {
                let ds = r.ds.as_ref()?;
                (ds.seq.late_enabled() && ds.late.next_w != 0 && now >= ds.late.next_w).then_some(*id)
            })
            .collect();
        for rid in due {
            let mut f = {
                let Some(ds) = self.rooms.get(&rid).and_then(|r| r.ds.as_ref()) else {
                    continue;
                };
                if self.cfg.late_log_v2 {
                    self.lf_fields_v2(rid, ds, true)
                } else {
                    self.lf_fields(rid, ds)
                }
            };
            let w = {
                let ds = self.rooms.get_mut(&rid).and_then(|r| r.ds.as_mut()).expect("due");
                ds.late.next_w = now + LATE_WINDOW_US;
                ds.late.windows += 1;
                if self.cfg.late_log_v2 {
                    Self::lf_snap(ds);
                }
                ds.late.windows
            };
            f.insert(1, ("w", w.into()));
            let kind = if self.cfg.late_log_v2 { "late_fill_w2" } else { "late_fill_w" };
            self.ev(now, rid, kind, f);
        }
    }

    /// The DataSharing session `ds` of `room_id` closed (taken out of the
    /// room): add its totals to the counters and write its `late_fill`
    /// record.
    pub(super) fn lf_closed(&mut self, now: u64, room_id: u32, ds: &mut RoomDs) {
        if !ds.seq.late_enabled() {
            return;
        }
        Self::lf_sync(&mut self.counters.late_fill, ds);
        self.counters.late_fill.sessions += 1;
        if !self.cfg.evlog {
            return;
        }
        if self.cfg.late_log_v2 {
            let f = self.lf_fields_v2(room_id, ds, false);
            self.ev(now, room_id, "late_fill2", f);
            return;
        }
        let f = self.lf_fields(room_id, ds);
        self.ev(now, room_id, "late_fill", f);
    }
}
