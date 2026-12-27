//! B15 late fill (PLAN §8.1 ruling 103, "Geç kalanı bekleme";
//! `docs/v31/w1_B15_design.md`): the sequencer side. A child module of
//! [`super`] (`dsseq`), so it reaches the sequencer's private state; the
//! hooks in `dsseq.rs` are one line each and do nothing while late fill is
//! off ([`Sequencer::enable_late`] never called: the relay's
//! `--late-fill off`, the default). With it off the sequencer is
//! byte-identical to the one before B15.
//!
//! - **Close at a deadline** ([`Sequencer::close_late`], called by the
//!   relay when the set's deadline has passed): the members still missing in
//!   set n get a *substitute*, a record the sequencer builds like a K1
//!   statue's from the station's **newest real record received** (late ones
//!   included): its TP block and flag2, its keys (mask 0x2FFF), flag 0x08 |
//!   its bit 0, the RNG word of a real record of the same set, no message.
//!   Refused (the set waits, as today) when no real input of set n is there
//!   (nobody arrived), a real record of the set carries a message or a start
//!   barrier (flag bits 1 / 2: Results, barriers and menus stay lockstep), a
//!   missing station has sent no record yet, its newest record carries
//!   bit 1 / bit 2, or its newest real input is more than `stale`
//!   inputs older than the one replaced (a silent station waits after
//!   `stale` sets; K1's 4.5 s statue follows unchanged). C-DOKUNMA (3.6,
//!   owner decision P5, H-155): a newest record that TOUCHES is repeated
//!   like a held key (the stylus stays at its last point for the set);
//!   until then it was refused (`not_idle`, 1,186 refusals of one touch
//!   player on 4 Dec).
//! - **Late inputs**: the real input of a substituted index is accepted as
//!   *late* (no I3 check against the substitute; the hash a re-send of it is
//!   checked against becomes its own), its record becomes the station's
//!   newest, and its hidden key presses (`keys & !previous real keys`, less
//!   what the substitute already showed) are carried. The input ack stops at
//!   the oldest substituted index whose real input has not arrived, so the
//!   station keeps re-sending it (real receipt only, as today).
//! - **Carry** (`Carry::Full` of the simulation): at composition a pending
//!   press is OR-ed into the station's next record when that record's
//!   previous one showed the key up; a key shown held gets a one-record
//!   release, then the press. The I3 hash of a carried real record stays
//!   that of the received bytes. Statues never carry.
//! - **Party (V22)**: a substituted owner's driven members get the owner's
//!   newest PARTY keys; late PARTY keys carry per virtual station.

use std::collections::{BTreeMap, VecDeque};

use super::{ComposedSet, Sequencer, K1_RECORD_LEN, RESEND_WINDOW};
use crate::proto::wire::PARTY_KEY_MASK;
use crate::rng::hash64;

/// Staleness cap (design §2.2): a missing station is replaced only while its
/// newest real input is at most this many inputs older than the one
/// replaced (0.5 s); then the set waits as today.
pub const LATE_STALE_DEFAULT: u64 = 30;

/// Why [`Sequencer::close_late`] did not compose (the set waits).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LateRefusal {
    /// Late fill is off for this sequencer.
    Off,
    Halted,
    /// Not BLT2's 32-byte record.
    Shape,
    /// Nothing is missing (the set was composed).
    Complete,
    /// No real input of the set is there: the room waits.
    NoRealInput,
    /// A real record of the set carries a message or a start barrier.
    SetBusy,
    /// A missing station has sent no real record yet.
    NoRecord,
    /// A missing station's newest record carries bit 1 / bit 2 (C-DOKUNMA:
    /// a touching one is repeated; the log name `not_idle` stays).
    NotIdle,
    /// A missing station's newest real input is older than the staleness cap.
    Stale,
}

impl LateRefusal {
    pub fn name(self) -> &'static str {
        match self {
            LateRefusal::Off => "off",
            LateRefusal::Halted => "halted",
            LateRefusal::Shape => "shape",
            LateRefusal::Complete => "complete",
            LateRefusal::NoRealInput => "no_input",
            LateRefusal::SetBusy => "set_busy",
            LateRefusal::NoRecord => "no_record",
            LateRefusal::NotIdle => "not_idle",
            LateRefusal::Stale => "stale",
        }
    }
}

/// Per member, over the session.
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct LateMemberStats {
    /// records of this member the sequencer substituted (driven members:
    /// records built from substitute keys of their owner)
    pub substituted: u64,
    /// its real inputs that arrived after their substitute
    pub late_inputs: u64,
    /// key presses carried into a later record of it
    pub carried: u64,
    /// longest run of consecutive substituted records
    pub run_max: u64,
    #[serde(skip)]
    run: u64,
    /// NET-L (O9): the key age of its substitutes (inputs between the one
    /// replaced and the newest real input received), by age; the last
    /// bucket holds [`AGE_BUCKETS`] - 1 and more. Not serialised: only the
    /// relay's `--late-log v2` records read it.
    #[serde(skip)]
    pub age_hist: [u32; AGE_BUCKETS],
}

/// Buckets of [`LateMemberStats::age_hist`].
pub const AGE_BUCKETS: usize = 32;

/// The sequencer's late-fill counters (session totals).
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct LateStats {
    /// sets composed by [`Sequencer::close_late`] (at least one substitute)
    pub sets_filled: u64,
    pub substituted: u64,
    pub late_inputs: u64,
    pub carried: u64,
    /// late inputs whose previous real input was unknown (nothing carried)
    pub carry_unknown: u64,
}

/// A record may stand in for a late station's next one only when it asks
/// nothing of the game that a repeat could invent: no message (flag bit 1),
/// no start barrier / RNG-sync (bit 2). C-DOKUNMA (owner decision P5): a
/// touching record (+0x04, TP written) is repeatable too: the substitute
/// keeps its TP block, so the stylus stays held at the same point for that
/// set, as keys are held; it never shows a new touch (a press edge) the
/// station did not send. Equal to `replaysim::deadline::substitutable`
/// (tested).
pub fn late_idle(r: &[u8]) -> bool {
    if r.len() < K1_RECORD_LEN {
        return false;
    }
    r[0x0A] & 0x06 == 0
}

/// The substitute of a late station's record (design §2.2, the simulation's
/// `late_record`): `last`'s TP block and flag2, `last`'s keys (mask 0x2FFF),
/// flag 0x08 | `last`'s bit 0, the RNG word `seed`, no message.
pub fn late_substitute(last: &[u8], seed: &[u8]) -> Vec<u8> {
    let mut r = vec![0u8; K1_RECORD_LEN];
    if last.len() < K1_RECORD_LEN || seed.len() < 4 {
        return r;
    }
    r[0..8].copy_from_slice(&last[0..8]);
    let k = u16::from_le_bytes([last[0x08], last[0x09]]) & PARTY_KEY_MASK;
    r[0x08..0x0A].copy_from_slice(&k.to_le_bytes());
    r[0x0A] = 0x08 | (last[0x0A] & 0x01);
    r[0x0B] = last[0x0B];
    r[0x0C..0x10].copy_from_slice(&seed[0..4]);
    r
}

/// The full carry (the simulation's `apply_carry(Carry::Full, ..)`): the
/// keys of a record (`base`) after the carry of the pending presses, given
/// the keys of the member's previous record (`last`). A pending key `last`
/// shows up is pressed now; one `last` shows held is released now and
/// pressed with the next record. A press the record shows leaves `pending`.
pub fn carry_full(base: u16, last: u16, pending: &mut u16) -> u16 {
    let mut k = base | (*pending & !last);
    let hold = *pending & last;
    k &= !hold;
    *pending = hold;
    *pending &= !(k & !last);
    k
}

fn keys_of(r: &[u8]) -> u16 {
    if r.len() < K1_RECORD_LEN {
        return 0;
    }
    u16::from_le_bytes([r[0x08], r[0x09]]) & PARTY_KEY_MASK
}

#[derive(Clone, Debug, Default)]
struct LateMember {
    /// substituted input indices of the recent window: true once the real
    /// input arrived
    subst: BTreeMap<u64, bool>,
    /// real keys by input index (recent window), for the press edges
    real_keys: BTreeMap<u64, u16>,
    /// composed keys by input index (recent window)
    comp_keys: BTreeMap<u64, u16>,
    /// newest real input received: (index, record)
    newest: Option<(u64, Vec<u8>)>,
    /// keys of the last record composed (after the carry)
    last_keys: u16,
    /// presses waiting to be shown
    pending: u16,
    stats: LateMemberStats,
}

impl LateMember {
    /// Keys the composed stream showed *pressed* at input `i` (up at i - 1,
    /// down at i; unknown i - 1: down at i). Such a press of a late input
    /// was not hidden (a substitute built from a newer input showed it), so
    /// carrying it would show it twice.
    fn shown_press(&self, i: u64) -> u16 {
        let at = self.comp_keys.get(&i).copied().unwrap_or(0);
        let before = i.checked_sub(1).and_then(|p| self.comp_keys.get(&p).copied()).unwrap_or(0);
        at & !before
    }

    fn prune(&mut self, i: u64) {
        // the same horizon as the I3 hashes (`recent`, RESEND_WINDOW)
        let keep = i.saturating_sub(RESEND_WINDOW - 1);
        while self.subst.first_key_value().map_or(false, |(x, _)| *x < keep) {
            self.subst.pop_first();
        }
        while self.comp_keys.first_key_value().map_or(false, |(x, _)| *x < keep) {
            self.comp_keys.pop_first();
        }
        while self.real_keys.first_key_value().map_or(false, |(x, _)| *x < keep) {
            self.real_keys.pop_first();
        }
    }
}

/// The late-fill state of one sequencer (boxed: absent with the flag off).
#[derive(Clone, Debug, Default)]
pub struct LateFill {
    pub stale: u64,
    m: [LateMember; 8],
    /// V22 owners: PARTY keys by owner input index (recent window) and the
    /// newest received
    party_real: [BTreeMap<u64, Vec<u16>>; 8],
    party_newest: [Option<(u64, Vec<u16>)>; 8],
    pub stats: LateStats,
}

impl LateFill {
    /// A member slot (re)starts (a late join).
    pub(super) fn reset(&mut self, aid: u8) {
        if let Some(m) = self.m.get_mut(aid as usize) {
            *m = LateMember::default();
        }
        if let Some(p) = self.party_real.get_mut(aid as usize) {
            p.clear();
        }
        if let Some(p) = self.party_newest.get_mut(aid as usize) {
            *p = None;
        }
    }

    /// The cumulative input ack: real receipt only (the oldest substituted
    /// index whose real input has not arrived, else `recv_next`).
    pub(super) fn ack(&self, aid: u8, recv_next: u64) -> u64 {
        match self.m[aid as usize].subst.iter().find(|(_, got)| !**got) {
            Some((i, _)) => (*i).min(recv_next),
            None => recv_next,
        }
    }

    /// An on-time real input was accepted.
    pub(super) fn learn(&mut self, aid: u8, i: u64, d: &[u8]) {
        let m = &mut self.m[aid as usize];
        m.real_keys.insert(i, keys_of(d));
        if m.newest.as_ref().map_or(true, |(ni, _)| i > *ni) {
            m.newest = Some((i, d.to_vec()));
        }
    }

    /// Input `i` of `aid`, already composed: true when it is the real input
    /// of a substitute (accepted as late; its hash replaces the substitute's
    /// in `recent`), false otherwise (the usual re-send check follows).
    pub(super) fn take_late(&mut self, aid: u8, i: u64, d: &[u8], recent: &mut VecDeque<(u64, u64)>) -> bool {
        let m = &mut self.m[aid as usize];
        match m.subst.get_mut(&i) {
            Some(got) if !*got => *got = true,
            _ => return false,
        }
        if let Some(e) = recent.iter_mut().find(|(x, _)| *x == i) {
            e.1 = hash64(d);
        }
        let k = keys_of(d);
        match i.checked_sub(1).and_then(|p| m.real_keys.get(&p).copied()) {
            Some(prev) => m.pending |= k & !prev & !m.shown_press(i),
            None => self.stats.carry_unknown += 1,
        }
        m.real_keys.insert(i, k);
        if m.newest.as_ref().map_or(true, |(ni, _)| i > *ni) {
            m.newest = Some((i, d.to_vec()));
        }
        m.stats.late_inputs += 1;
        self.stats.late_inputs += 1;
        true
    }

    /// A record of `aid` (input `i`) is composed: the carry (`carry` false:
    /// a statue, whose pending presses are dropped), the keys and run
    /// bookkeeping. Returns the record as it goes into the set.
    pub(super) fn compose_record(&mut self, aid: u8, i: u64, mut d: Vec<u8>, carry: bool) -> Vec<u8> {
        let m = &mut self.m[aid as usize];
        if d.len() >= K1_RECORD_LEN {
            let raw = u16::from_le_bytes([d[0x08], d[0x09]]);
            let base = raw & PARTY_KEY_MASK;
            let k = if carry {
                carry_full(base, m.last_keys, &mut m.pending)
            } else {
                m.pending = 0;
                base
            };
            if k != base {
                let added = (k & !base).count_ones() as u64;
                m.stats.carried += added;
                self.stats.carried += added;
                d[0x08..0x0A].copy_from_slice(&((raw & !PARTY_KEY_MASK) | k).to_le_bytes());
            }
            m.last_keys = k;
            m.comp_keys.insert(i, k);
        }
        if m.subst.contains_key(&i) {
            m.stats.run += 1;
            m.stats.run_max = m.stats.run_max.max(m.stats.run);
        } else {
            m.stats.run = 0;
        }
        m.prune(i);
        d
    }

    /// V22: PARTY keys of an owner's input `i` were taken (on time).
    pub(super) fn party_learn(&mut self, owner: u8, i: u64, k: &[u16]) {
        let o = owner as usize;
        self.party_real[o].insert(i, k.to_vec());
        let keep = i.saturating_sub(RESEND_WINDOW - 1);
        while self.party_real[o].first_key_value().map_or(false, |(x, _)| *x < keep) {
            self.party_real[o].pop_first();
        }
        if self.party_newest[o].as_ref().map_or(true, |(ni, _)| i > *ni) {
            self.party_newest[o] = Some((i, k.to_vec()));
        }
    }

    /// The owner's input `i` is substituted and awaiting its real input.
    pub(super) fn awaiting(&self, owner: u8, i: u64) -> bool {
        self.m[owner as usize].subst.get(&i) == Some(&false)
    }

    /// The keys a substituted owner input gives its driven members.
    pub(super) fn party_fresh(&self, owner: u8, nv: usize) -> Vec<u16> {
        match self.party_newest[owner as usize].as_ref() {
            Some((_, k)) => (0..nv).map(|v| k.get(v).copied().unwrap_or(0)).collect(),
            None => vec![0; nv],
        }
    }

    /// V22: late PARTY keys `k` of the owner's substituted input `i`: the
    /// press edges of each virtual station (`driven`: (aid, key index, its
    /// input index of the same set)) go to that member's pending presses.
    pub(super) fn party_late(&mut self, owner: u8, i: u64, k: &[u16], driven: &[(u8, u8, u64)]) {
        let o = owner as usize;
        let prev = i.checked_sub(1).and_then(|p| self.party_real[o].get(&p).cloned());
        if let Some(prev) = prev.as_ref() {
            for &(a, v, di) in driven {
                let kv = k.get(v as usize).copied().unwrap_or(0) & PARTY_KEY_MASK;
                let pv = prev.get(v as usize).copied().unwrap_or(0) & PARTY_KEY_MASK;
                let m = &mut self.m[a as usize];
                m.pending |= kv & !pv & !m.shown_press(di);
            }
        } else if !driven.is_empty() {
            self.stats.carry_unknown += 1;
        }
        self.party_learn(owner, i, k);
    }

    /// A driven member's record of input `i` was built from substitute keys.
    pub(super) fn note_driven_subst(&mut self, aid: u8, i: u64) {
        let m = &mut self.m[aid as usize];
        m.subst.insert(i, true);
        m.stats.substituted += 1;
    }
}

impl Sequencer {
    /// B15: turn late fill on for this session (the relay's
    /// `--late-fill on`). `stale`: the staleness cap ([`LATE_STALE_DEFAULT`]).
    pub fn enable_late(&mut self, stale: u64) {
        self.late = Some(Box::new(LateFill {
            stale,
            ..LateFill::default()
        }));
    }

    pub fn late_enabled(&self) -> bool {
        self.late.is_some()
    }

    pub fn late_stats(&self) -> Option<&LateStats> {
        self.late.as_deref().map(|l| &l.stats)
    }

    /// Per-member late-fill counters (None with late fill off).
    pub fn late_member(&self, aid: u8) -> Option<&LateMemberStats> {
        self.late.as_deref().and_then(|l| l.m.get(aid as usize)).map(|m| &m.stats)
    }

    /// B15: the deadline of the next set (`next_n`) has passed: compose it
    /// with substitutes for its missing members (module doc). Returns the
    /// sets composed (the filled one and any that its inputs complete) and
    /// the number of substitutes, or why the set waits.
    pub fn close_late(&mut self) -> Result<(Vec<ComposedSet>, u32), LateRefusal> {
        let stale = match self.late.as_deref() {
            Some(l) => l.stale,
            None => return Err(LateRefusal::Off),
        };
        if self.halted.is_some() {
            return Err(LateRefusal::Halted);
        }
        if self.data_len != K1_RECORD_LEN {
            return Err(LateRefusal::Shape);
        }
        let n = self.next_n;
        if self.members.iter().flatten().any(|m| m.statue.is_some()) {
            self.fill_statues(n);
        }
        if self.members.iter().flatten().any(|m| m.driven.is_some()) {
            self.fill_driven(n);
        }
        let mut missing: Vec<(u8, u64)> = Vec::new();
        let mut seed: Option<[u8; 4]> = None;
        let mut busy = false;
        for a in 0..8u8 {
            let Some(m) = self.members[a as usize].as_ref() else {
                continue;
            };
            if m.j > n {
                continue;
            }
            let i = n - m.j;
            let real = m.statue.is_none() && m.driven.is_none();
            match m.pending.get(&i) {
                Some(d) if real => {
                    if seed.is_none() {
                        let mut s = [0u8; 4];
                        s.copy_from_slice(&d[0x0C..0x10]);
                        seed = Some(s);
                    }
                    if d[0x0A] & 0x06 != 0 {
                        busy = true;
                    }
                }
                Some(_) => {}
                None if real => missing.push((a, i)),
                // a statue's or a driven member's record waits for its source
                // (the lead) or its owner: filled once those are in
                None => {}
            }
        }
        if missing.is_empty() {
            let out = self.compose();
            return if out.is_empty() { Err(LateRefusal::Complete) } else { Ok((out, 0)) };
        }
        let Some(seed) = seed else {
            return Err(LateRefusal::NoRealInput);
        };
        if busy {
            return Err(LateRefusal::SetBusy);
        }
        {
            let lf = self.late.as_deref().expect("checked");
            for &(a, i) in &missing {
                let Some((ni, rec)) = lf.m[a as usize].newest.as_ref() else {
                    return Err(LateRefusal::NoRecord);
                };
                if !late_idle(rec) {
                    return Err(LateRefusal::NotIdle);
                }
                if i.saturating_sub(*ni) > stale {
                    return Err(LateRefusal::Stale);
                }
            }
        }
        let count = missing.len() as u32;
        for (a, i) in missing {
            let rec = {
                let lf = self.late.as_deref_mut().expect("checked");
                let lm = &mut lf.m[a as usize];
                let (ni, newest) = lm.newest.as_ref().expect("checked");
                let age = (i.saturating_sub(*ni) as usize).min(AGE_BUCKETS - 1);
                let rec = late_substitute(newest, &seed);
                lm.subst.insert(i, false);
                lm.stats.substituted += 1;
                lm.stats.age_hist[age] = lm.stats.age_hist[age].saturating_add(1);
                lf.stats.substituted += 1;
                rec
            };
            {
                let m = self.members[a as usize].as_mut().expect("member");
                m.pending.insert(i, rec);
                while m.pending.contains_key(&m.recv_next) {
                    m.recv_next += 1;
                }
            }
            // V22: a substituted owner's driven members take its newest keys
            if self.party[a as usize].is_some() {
                self.late_fix_party(a, i, n);
            }
        }
        let out = self.compose();
        if let Some(lf) = self.late.as_deref_mut() {
            if !out.is_empty() {
                lf.stats.sets_filled += 1;
            }
        }
        Ok((out, count))
    }

    /// V22: the PARTY keys of owner input `i` (set `n`) whose DS input was
    /// substituted: the keys that came for it, else the owner's newest.
    fn late_fix_party(&mut self, owner: u8, i: u64, n: u64) {
        let driven: Vec<(u8, u64)> = (1..8u8)
            .filter_map(|a| {
                let m = self.members[a as usize].as_ref()?;
                (m.driven.map_or(false, |d| d.0 == owner) && m.j <= n).then(|| (a, n - m.j))
            })
            .collect();
        let Some(p) = self.party[owner as usize].as_mut() else {
            return;
        };
        let nv = p.nv as usize;
        let k = match p.keys.remove(&i) {
            Some(k) => k,
            None => self.late.as_deref().map_or_else(|| vec![0; nv], |l| l.party_fresh(owner, nv)),
        };
        p.fixed.insert(i, k);
        if let Some(lf) = self.late.as_deref_mut() {
            for (a, di) in driven {
                lf.note_driven_subst(a, di);
            }
        }
    }

    /// V22 hook of [`Sequencer::add_party_keys`]: keys taken on time
    /// (`taken`) and keys of already accepted inputs (`late`).
    pub(super) fn late_party_keys(&mut self, owner: u8, taken: &[(u64, Vec<u16>)], late: &[(u64, Vec<u16>)]) {
        if self.late.is_none() {
            return;
        }
        let jo = self.members[owner as usize].as_ref().map(|m| m.j);
        for (i, k) in taken {
            if let Some(lf) = self.late.as_deref_mut() {
                lf.party_learn(owner, *i, k);
            }
        }
        for (i, k) in late {
            let awaiting = self.late.as_deref().map_or(false, |l| l.awaiting(owner, *i));
            if !awaiting {
                continue;
            }
            let Some(jo) = jo else {
                continue;
            };
            let n = jo + i;
            let driven: Vec<(u8, u8, u64)> = (1..8u8)
                .filter_map(|a| {
                    let m = self.members[a as usize].as_ref()?;
                    let (o, idx) = m.driven?;
                    (o == owner && m.j <= n).then(|| (a, idx, n - m.j))
                })
                .collect();
            if let Some(lf) = self.late.as_deref_mut() {
                lf.party_late(owner, *i, k, &driven);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::super::*;
    use super::*;
    use crate::replaysim::deadline::{apply_carry, substitutable, Carry};
    use crate::rng::Rng;

    /// A battle-shaped record (flag 0x09, TP released) of `aid` with `keys`
    /// and the RNG word of set `n`.
    fn rec(aid: u8, n: u64, keys: u16) -> Vec<u8> {
        let mut r = vec![0u8; 32];
        r[0..8].copy_from_slice(&K1_TP_RELEASED);
        r[0x08..0x0A].copy_from_slice(&keys.to_le_bytes());
        r[0x0A] = 0x09;
        r[0x0B] = if aid == 0 { 0x07 } else { 0 };
        r[0x0C..0x10].copy_from_slice(&((n as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
        r
    }

    fn slot_keys(set: &ComposedSet, aid: u8) -> u16 {
        let o = (set.recv_bitmap & ((1u16 << aid) - 1)).count_ones() as usize * 32;
        u16::from_le_bytes([set.data[o + 8], set.data[o + 9]])
    }

    fn slot(set: &ComposedSet, aid: u8) -> &[u8] {
        let o = (set.recv_bitmap & ((1u16 << aid) - 1)).count_ones() as usize * 32;
        &set.data[o..o + 32]
    }

    /// A 3-member sequencer at L = 3 with late fill, run on time for `warm`
    /// inputs (keys 0).
    fn seq3(warm: u64) -> Sequencer {
        let (mut s, _) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        s.enable_late(LATE_STALE_DEFAULT);
        for i in 0..warm {
            for a in 0..3u8 {
                s.add_inputs(a, i, &[&rec(a, i + 3, 0)]).unwrap();
            }
        }
        s
    }

    #[test]
    fn carry_and_idle_equal_the_simulation() {
        let mut rng = Rng::new(7);
        for _ in 0..20_000 {
            let (b, l, p) = (rng.next_u64() as u16 & 0x2FFF, rng.next_u64() as u16 & 0x2FFF, rng.next_u64() as u16 & 0x2FFF);
            let (mut p1, mut p2) = (p, p);
            assert_eq!(carry_full(b, l, &mut p1), apply_carry(Carry::Full, b, l, &mut p2));
            assert_eq!(p1, p2);
        }
        let mut r = rec(1, 5, 0);
        for flag in 0..=255u8 {
            for touch in [0u16, 1, 0x100] {
                r[0x0A] = flag;
                r[0x04..0x06].copy_from_slice(&touch.to_le_bytes());
                assert_eq!(late_idle(&r), substitutable(&r));
            }
        }
    }

    #[test]
    fn substitute_is_the_k1_style_record_with_the_newest_keys() {
        let mut s = seq3(5);
        // aid 2 sends input 5 (keys A) on time, then is late for input 6
        for a in 0..3u8 {
            s.add_inputs(a, 5, &[&rec(a, 8, if a == 2 { 1 } else { 0 })]).unwrap();
        }
        for a in 0..2u8 {
            assert!(s.add_inputs(a, 6, &[&rec(a, 9, 0)]).unwrap().is_empty());
        }
        let (out, k) = s.close_late().unwrap();
        assert_eq!((out.len(), k), (1, 1));
        let set = &out[0];
        assert_eq!((set.n, set.recv_bitmap), (9, 0x07));
        let sub = slot(set, 2);
        assert_eq!(&sub[0..8], &K1_TP_RELEASED);
        assert_eq!(u16::from_le_bytes([sub[8], sub[9]]), 1, "the newest real keys");
        assert_eq!(sub[0x0A], 0x09);
        assert_eq!(sub[0x0B], 0);
        assert_eq!(&sub[0x0C..0x10], &slot(set, 0)[0x0C..0x10], "the RNG word of a real record of the set");
        assert!(sub[0x10..].iter().all(|b| *b == 0));
        assert_eq!(s.late_member(2).unwrap().substituted, 1);
        // the ack stops at the substituted input until its real input arrives
        assert_eq!(s.input_ack(2), Some(6));
        assert_eq!(s.input_ack(0), Some(7));
        // the real input 6 arrives late (keys differ from the substitute): no
        // I3, the ack moves on, a re-send of it is checked against its own hash
        let late = rec(2, 9, 3);
        s.add_inputs(2, 6, &[&late]).unwrap();
        assert_eq!(s.asserts.total(), 0);
        assert!(!s.is_halted());
        assert_eq!(s.input_ack(2), Some(7));
        assert_eq!(s.late_member(2).unwrap().late_inputs, 1);
        s.add_inputs(2, 6, &[&late]).unwrap();
        assert_eq!(s.asserts.total(), 0);
        let (mut s2, _) = (s, ());
        // a differing re-send of it is still an I3 violation (non-strict here)
        s2.strict = false;
        s2.add_inputs(2, 6, &[&rec(2, 9, 7)]).unwrap_or_default();
        assert_eq!(s2.asserts.i3, 1);
    }

    #[test]
    fn nobody_arrived_waits_and_flag_off_refuses() {
        let mut s = seq3(4);
        assert_eq!(s.close_late().unwrap_err(), LateRefusal::NoRealInput);
        assert_eq!(s.next_n(), 7);
        let (mut off, _) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        assert_eq!(off.close_late().unwrap_err(), LateRefusal::Off);
        assert!(!off.late_enabled());
        assert!(off.late_stats().is_none());
    }

    #[test]
    fn refusals_message_barrier_touch_stale_and_no_record() {
        // no record yet: the first inputs
        let mut s = seq3(0);
        s.add_inputs(0, 0, &[&rec(0, 3, 0)]).unwrap();
        s.add_inputs(1, 0, &[&rec(1, 3, 0)]).unwrap();
        assert_eq!(s.close_late().unwrap_err(), LateRefusal::NoRecord);
        // a real record of the set carries a message (bit 1) or a barrier (bit 2)
        for bit in [0x02u8, 0x04] {
            let mut s = seq3(3);
            let mut r0 = rec(0, 6, 0);
            r0[0x0A] |= bit;
            s.add_inputs(0, 3, &[&r0]).unwrap();
            s.add_inputs(1, 3, &[&rec(1, 6, 0)]).unwrap();
            assert_eq!(s.close_late().unwrap_err(), LateRefusal::SetBusy);
        }
        // the late station's newest record carries bit 1 (a message) or bit 2
        // (a barrier), also while touching
        for (flag, touch) in [(0x0Bu8, 0u16), (0x0D, 0), (0x0B, 1), (0x0D, 1)] {
            let mut s = seq3(3);
            for a in 0..3u8 {
                let mut r = rec(a, 6, 0);
                if a == 2 {
                    r[0x0A] = flag;
                    r[0x04..0x06].copy_from_slice(&touch.to_le_bytes());
                }
                s.add_inputs(a, 3, &[&r]).unwrap();
            }
            s.add_inputs(0, 4, &[&rec(0, 7, 0)]).unwrap();
            s.add_inputs(1, 4, &[&rec(1, 7, 0)]).unwrap();
            assert_eq!(s.close_late().unwrap_err(), LateRefusal::NotIdle);
        }
        // a silent station is replaced for `stale` inputs, then the set waits
        let mut s = seq3(3);
        let mut filled = 0;
        for i in 3..3 + LATE_STALE_DEFAULT + 5 {
            s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
            s.add_inputs(1, i, &[&rec(1, i + 3, 0)]).unwrap();
            match s.close_late() {
                Ok((out, 1)) => {
                    assert_eq!(out.len(), 1);
                    filled += 1;
                }
                Err(e) => {
                    assert_eq!(e, LateRefusal::Stale);
                    break;
                }
                Ok(x) => panic!("{:?}", x.1),
            }
        }
        assert_eq!(filled, LATE_STALE_DEFAULT);
        assert_eq!(s.late_member(2).unwrap().run_max, LATE_STALE_DEFAULT);
        assert_eq!(s.input_ack(2), Some(3));
    }

    /// C-DOKUNMA (P5): a late station whose newest record touches is filled;
    /// the substitute repeats that touch (TP block, flag bit 0) like a held
    /// key, for a held stylus and for a drag (the newest point), and the real
    /// inputs that arrive late are taken as late inputs (no I3).
    #[test]
    fn touching_newest_record_is_repeated() {
        let touch_rec = |a: u8, n: u64, x: u16, y: u16| {
            let mut r = rec(a, n, 0);
            r[0..8].copy_from_slice(&[x as u8, (x >> 8) as u8, y as u8, (y >> 8) as u8, 1, 0, 0, 0]);
            r[0x0A] = 0x09;
            r
        };
        // held still (same point) and dragging (a new point every input)
        for drag in [false, true] {
            let mut s = seq3(3);
            let pt = |i: u64| if drag { (40 + 3 * i as u16, 90 + i as u16) } else { (128, 96) };
            let (x, y) = pt(3);
            for a in 0..3u8 {
                let r = if a == 2 { touch_rec(2, 6, x, y) } else { rec(a, 6, 0) };
                s.add_inputs(a, 3, &[&r]).unwrap();
            }
            // aid 2 is late for inputs 4..8: each set is filled with its newest touch
            for i in 4..9u64 {
                s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
                s.add_inputs(1, i, &[&rec(1, i + 3, 0)]).unwrap();
                let (out, k) = s.close_late().unwrap();
                assert_eq!((out.len(), k), (1, 1));
                let sub = slot(&out[0], 2);
                assert_eq!(&sub[0..8], &touch_rec(2, 6, x, y)[0..8], "the newest touch, held");
                assert_eq!(sub[0x0A], 0x09);
                assert_eq!(&sub[0x0C..0x10], &slot(&out[0], 0)[0x0C..0x10]);
                assert!(sub[0x10..].iter().all(|b| *b == 0));
            }
            assert_eq!(s.late_member(2).unwrap().substituted, 5);
            // the real inputs 4..8 (the drag goes on) arrive late: accepted, no I3
            let late: Vec<Vec<u8>> = (4..9u64).map(|i| touch_rec(2, i + 3, pt(i).0, pt(i).1)).collect();
            let refs: Vec<&[u8]> = late.iter().map(|v| &v[..]).collect();
            s.add_inputs(2, 4, &refs).unwrap();
            assert_eq!(s.asserts.total(), 0);
            assert!(!s.is_halted());
            assert_eq!(s.late_member(2).unwrap().late_inputs, 5);
            assert_eq!(s.input_ack(2), Some(9));
            // the next fill repeats the newest touch received (input 8's point)
            s.add_inputs(0, 9, &[&rec(0, 12, 0)]).unwrap();
            s.add_inputs(1, 9, &[&rec(1, 12, 0)]).unwrap();
            let (out, _) = s.close_late().unwrap();
            let (x8, y8) = pt(8);
            assert_eq!(&slot(&out[0], 2)[0..8], &touch_rec(2, 0, x8, y8)[0..8]);
            // and a message set is still not filled, touching or not
            let mut m0 = rec(0, 13, 0);
            m0[0x0A] |= 0x02;
            s.add_inputs(0, 10, &[&m0]).unwrap();
            s.add_inputs(1, 10, &[&rec(1, 13, 0)]).unwrap();
            assert_eq!(s.close_late().unwrap_err(), LateRefusal::SetBusy);
        }
    }

    /// A press hidden in a late input is carried: as a one-record press when
    /// the key is up, as release-then-press when the stream shows it held; a
    /// press the substitute already showed is not shown twice.
    #[test]
    fn hidden_presses_are_carried_once() {
        let mut s = seq3(3);
        let mut comp: Vec<u16> = Vec::new();
        // aid 2: real keys by input: 3:0 4:A 5:A 6:0 7:0 (a 2-frame tap, all late)
        let real = |i: u64| -> u16 { if i == 4 || i == 5 { 1 } else { 0 } };
        // inputs 3 on time for everyone
        for a in 0..3u8 {
            for out in s.add_inputs(a, 3, &[&rec(a, 6, real(3) * (a == 2) as u16)]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        // inputs 4, 5 of aid 2 are late: substituted with keys 0
        for i in 4..6u64 {
            s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
            s.add_inputs(1, i, &[&rec(1, i + 3, 0)]).unwrap();
            let (out, _) = s.close_late().unwrap();
            comp.extend(out.iter().map(|x| slot_keys(x, 2)));
        }
        // they arrive, then input 6 (keys 0) on time
        s.add_inputs(2, 4, &[&rec(2, 7, real(4)), &rec(2, 8, real(5))]).unwrap();
        for a in 0..3u8 {
            for out in s.add_inputs(a, 6, &[&rec(a, 9, real(6) * (a == 2) as u16)]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        for a in 0..3u8 {
            for out in s.add_inputs(a, 7, &[&rec(a, 10, 0)]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        // composed aid-2 keys for inputs 3..7: 0, 0 (sub), 0 (sub), A (carried), 0
        assert_eq!(comp, vec![0, 0, 0, 1, 0]);
        assert_eq!(s.late_stats().unwrap().carried, 1);
        assert_eq!(s.asserts.total(), 0);

        // held: real 3:A 4:A 5:0 6:A 7:A (release + press inside the late gap),
        // the substitutes show A held -> one release, then the press
        let mut s = seq3(3);
        let real = |i: u64| -> u16 { if i == 5 { 0 } else { 1 } };
        let mut comp: Vec<u16> = Vec::new();
        for a in 0..3u8 {
            for out in s.add_inputs(a, 3, &[&rec(a, 6, if a == 2 { real(3) } else { 0 })]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        for a in 0..3u8 {
            for out in s.add_inputs(a, 4, &[&rec(a, 7, if a == 2 { real(4) } else { 0 })]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        for i in 5..7u64 {
            s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
            s.add_inputs(1, i, &[&rec(1, i + 3, 0)]).unwrap();
            let (out, _) = s.close_late().unwrap();
            comp.extend(out.iter().map(|x| slot_keys(x, 2)));
        }
        s.add_inputs(2, 5, &[&rec(2, 8, real(5)), &rec(2, 9, real(6))]).unwrap();
        for i in 7..9u64 {
            for a in 0..3u8 {
                for out in s.add_inputs(a, i, &[&rec(a, i + 3, if a == 2 { real(i) } else { 0 })]).unwrap() {
                    comp.push(slot_keys(&out, 2));
                }
            }
        }
        // 3:A 4:A 5:A(sub) 6:A(sub) 7: released (carry) 8: A again
        assert_eq!(comp, vec![1, 1, 1, 1, 0, 1]);
        assert_eq!(s.asserts.total(), 0);
    }

    /// K1: a statue whose source (the parent) is late gets its record from
    /// the parent's substitute (its RNG word, bits 1/2 clear); a statue never
    /// carries.
    #[test]
    fn statue_records_follow_a_substituted_parent() {
        let mut s = seq3(4);
        s.set_statue(2).unwrap();
        // aid 1 on time, aid 0 (parent) late
        s.add_inputs(1, 4, &[&rec(1, 7, 2)]).unwrap();
        let (out, k) = s.close_late().unwrap();
        assert_eq!((out.len(), k), (1, 1));
        let set = &out[0];
        assert_eq!(set.recv_bitmap, 0x07);
        assert_eq!(&slot(set, 2)[0x0C..0x10], &slot(set, 1)[0x0C..0x10]);
        assert_eq!(slot(set, 0)[0x0B], 0x07, "the parent's flag2 repeated");
        assert_eq!(slot_keys(set, 2), 0);
        assert_eq!(s.asserts.total(), 0);
    }

    /// V22: a substituted owner's driven member takes the owner's newest
    /// PARTY keys; a press in late PARTY keys is carried to it.
    #[test]
    fn party_driven_members_follow_their_substituted_owner() {
        let (mut s, _) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        s.enable_late(LATE_STALE_DEFAULT);
        s.set_party_owner(1, 1);
        s.set_driven(2, 1, 0).unwrap();
        let pk = |i: u64| -> u16 { if i == 6 { 0x10 } else { 0 } };
        let mut comp: Vec<u16> = Vec::new();
        for i in 0..5u64 {
            s.add_party_keys(1, i, 1, &[pk(i)]).unwrap();
            s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
            for out in s.add_inputs(1, i, &[&rec(1, i + 3, 0)]).unwrap() {
                comp.push(slot_keys(&out, 2));
            }
        }
        // the owner (aid 1) is late for inputs 5, 6
        for i in 5..7u64 {
            s.add_inputs(0, i, &[&rec(0, i + 3, 0)]).unwrap();
            let (out, k) = s.close_late().unwrap();
            assert_eq!(k, 1);
            comp.extend(out.iter().map(|x| slot_keys(x, 2)));
        }
        assert_eq!(s.late_member(2).unwrap().substituted, 2);
        // late PARTY keys (a press at 6) and DS inputs arrive, then 7 on time
        s.add_party_keys(1, 5, 1, &[pk(5), pk(6)]).unwrap();
        s.add_inputs(1, 5, &[&rec(1, 8, 0), &rec(1, 9, 0)]).unwrap();
        s.add_party_keys(1, 7, 1, &[0]).unwrap();
        s.add_inputs(0, 7, &[&rec(0, 10, 0)]).unwrap();
        for out in s.add_inputs(1, 7, &[&rec(1, 10, 0)]).unwrap() {
            comp.push(slot_keys(&out, 2));
        }
        assert_eq!(comp, vec![0, 0, 0, 0, 0, 0, 0, 0x10]);
        assert_eq!(s.asserts.total(), 0);
        assert_eq!(s.input_ack(1), Some(8));
    }

    /// Without late fill the hooks change nothing: the same inputs give the
    /// same sets as a sequencer with late fill that never closes early.
    #[test]
    fn enabled_but_never_closed_is_lockstep() {
        let (mut a, sa) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        let (mut b, sb) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        b.enable_late(LATE_STALE_DEFAULT);
        assert_eq!(sa, sb);
        let mut rng = Rng::new(3);
        for i in 0..200u64 {
            for x in 0..3u8 {
                let r = rec(x, i + 3, rng.next_u64() as u16 & 0x2FFF);
                assert_eq!(a.add_inputs(x, i, &[&r]).unwrap(), b.add_inputs(x, i, &[&r]).unwrap());
                assert_eq!(a.input_ack(x), b.input_ack(x));
            }
        }
        assert_eq!(b.late_stats().unwrap(), &LateStats::default());
    }
}
