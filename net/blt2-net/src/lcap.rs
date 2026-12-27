//! v3.1 LCAP + B10 (PLAN §8.1 rulings 92, 93, 101): the room creator's
//! key-delay ceiling and the ceiling recommendation.
//!
//! **Ceiling (LCAP, ruling 93).** The creator of a room picks the ceiling of
//! the automatic L with a stepper, 33..150 ms in one-frame steps (L = 2..9, ruling 111),
//! default 83 ms (L = 5, ruling 92). The lobby keeps the pick
//! ([`clamp_pick`]), the owner may change it until the match starts, and at
//! StartGame the relay room gets [`room_ceiling`] as its own `--l-max`: the
//! pick, never above the server's own `--l-max` (the hard bound). The
//! automatic L below it is unchanged. A room created without a pick (an app
//! before 3.1) keeps [`CEIL_DEFAULT`] (83 ms) even when the server allows
//! more.
//!
//! **Match summary (B10).** At the end of every DataSharing session the
//! relay folds its 10-s tick-ratio windows (`ladapt`) and their SLOWLOG
//! blame rows (who the room waited for, `slowlog`) into a [`MatchIn`] with
//! the members' whole-session round trips (the history the automatic L uses)
//! and, with B15 late fill on, each member's replaced inputs. [`recommend`]
//! turns it into the share of the time the room ran slow, the cause and a
//! recommended ceiling ([`Rec`]). The rule:
//!
//! 1. *What a member needs* ([`member_l`]): the automatic L's session rule,
//!    `p50 + k * (p99.5 - p50)` with the history margin `k` (2 / 1.5 / 1),
//!    `ceil((x + 8 ms) / F)`, uncapped. `wanted` = the largest over the room.
//!    A link is *spiky* when its p99.5 is at least [`SPIKY_TAIL_MS`] above its
//!    p50, or its own need is above 150 ms.
//! 2. *Who held the room up.* The member the room waited for in the slow
//!    windows (tick ratio below [`SLOW_RATIO`]), by summed wait; with late fill
//!    by replaced inputs (the room no longer waits; more than
//!    [`LATE_OK_PER_MIN`] a minute). One member with at least
//!    [`BLAME_ONE`] of it (and twice the next one's), or two with
//!    [`BLAME_TWO`] together, are the suspects; never everyone.
//! 3. *A spiky link is named, never covered* (`link`): the spiky suspects'
//!    slots, and the ceiling the *others* need (in lockstep never below the
//!    ceiling in use: the room keeps waiting for the spiky player). Raising the ceiling for one
//!    player's spikes would delay everyone's keys all match long (6 Nov: the
//!    rule wanted L = 11-12, about 200 ms, for Ekin; the cap cut it to 83).
//! 4. *Lockstep* (late fill off): a smooth room (less than [`SLOW_PCT_MIN`] %
//!    slow) keeps the smallest ceiling its round trips need, never above the
//!    one it was smooth with (`none`); a slow room whose need is above its
//!    ceiling gets that need (`ceiling`), or 150 ms when even that is short
//!    (`network`); a slow room inside its ceiling is not a ceiling matter:
//!    one or two suspects whose waits were mostly short (a frame or two, over
//!    and over) are a slow device (`player`), otherwise outages the room
//!    shared (`hiccup`); both keep the ceiling.
//! 5. *Late fill on* (B15): the room never waits for a late player, so the
//!    ceiling only has to cover the players' *normal* round trips (B15 design
//!    §2.4): every spiky member is left out of the need, whether or not he is
//!    the one replaced most (his spikes cost only his own keys). A suspect
//!    without a spiky link whose own need is above the ceiling is a far but
//!    steady player (`ceiling`: a higher ceiling stops replacing his keys);
//!    another is a slow device (`player`). Everyone replaced, nobody most:
//!    the lockstep need when it is above the ceiling (`ceiling`, `network`
//!    beyond 150 ms), else `hiccup`. Stalls with nobody to name (nobody's
//!    input arrived): `hiccup`. A room with a spiky or a jittery link gets one
//!    DS frame of headroom ([`JITTER_TAIL_MS`]): the deadline closes early.
//!    So with late fill a spiky player no longer sets the ceiling the room
//!    needs to run smoothly: in the 6 Nov-like room that ceiling drops from
//!    133 ms (lockstep; none at all with harsher spikes) to 83 ms, and the
//!    recommendation is 83 ms with his link named.
//!
//! **Live recommendation.** In the room, before and between matches:
//! [`live_l`] over the present members, from the relay's session history of
//! this room for a member that has one, else from the ping its app measures
//! on its own polls (`PollRoom.ping_ms`).
//!
//! The rule is validated against `replaysim` (lockstep and the B15 deadline
//! mode) on the 6 Nov-like profiles: `examples/lcap_rec.rs`,
//! `docs/v31/w1_LCAPB10.md`.

use crate::dsseq;
use crate::proto::lobby::MatchLcap;

/// The stepper's lowest ceiling (33 ms, ruling 111: the relay's global minimum).
pub const CEIL_MIN: u32 = dsseq::L_MIN;
/// The stepper's highest ceiling (150 ms, the protocol bound).
pub const CEIL_MAX: u32 = dsseq::L_MAX;
/// The ceiling of a room without a pick (83 ms, ruling 92).
pub const CEIL_DEFAULT: u32 = dsseq::L_AUTO_MAX_DEFAULT;
/// A 10-s window below this tick ratio is "slow" (the CLI's flag, `tick_match.below95`).
pub const SLOW_RATIO: f64 = 0.95;
/// Judged windows a session needs before it gets a summary (30 s).
pub const MIN_JUDGED: u32 = 3;
/// Below this share of slow time (%) a room counts as smooth.
pub const SLOW_PCT_MIN: u32 = 5;
/// One member with this share of the blame is the suspect.
pub const BLAME_ONE: f64 = 0.5;
/// Two members with this share together (each at least [`BLAME_SECOND`]).
pub const BLAME_TWO: f64 = 0.7;
pub const BLAME_SECOND: f64 = 0.25;
/// A link whose p99.5 is this far above its p50 is spiky (3 DS frames).
pub const SPIKY_TAIL_MS: f64 = 50.0;
/// With late fill on, a member needs more than this many replaced inputs per
/// minute to be named, and a player replaced at most this often counts as
/// served (twice a second, ~3 % of its inputs: a key a frame late now and
/// then; the B15 design took 73-101 per minute as fine). The validation's
/// "smooth" uses the same bound.
pub const LATE_OK_PER_MIN: f64 = 120.0;
/// A member's session history counts after this many seconds (as the
/// automatic L's session rule).
pub const HIST_MIN_S: f64 = 2.0;
/// With late fill on, a room with a spiky link, or with a link that is not
/// spiky but jittery (p99.5 at least this far above its p50), needs one DS
/// frame of headroom over the others' round trips: the deadline closes a set
/// 5 ms early on the estimate (srtt + 2 rttvar) of the station that sets it.
/// A jittery link's own estimate eats about a frame; a spiky player's,
/// inflated after his spikes, pulls the deadlines early for everyone. Without
/// it the good players are replaced instead of waited for: in
/// `examples/lcap_rec.rs` up to 361 times a minute in the `jitter` room at
/// 83 ms, and up to 1,461 in the Ekin-like room at 67 ms (2 of 3 seeds).
pub const JITTER_TAIL_MS: f64 = 15.0;

/// The creator's (or owner's) pick, clamped to the stepper.
pub fn clamp_pick(l: u32) -> u32 {
    l.clamp(CEIL_MIN, CEIL_MAX)
}

/// The ceiling a room's relay room gets: the pick ([`CEIL_DEFAULT`] without
/// one), never above the server's own bound.
pub fn room_ceiling(pick: Option<u32>, bound: u32) -> u32 {
    pick.map(clamp_pick).unwrap_or(CEIL_DEFAULT).min(bound).max(dsseq::L_MIN)
}

/// The ms the stepper shows for L (one DS frame taken as 16.7 ms: 33, 50, 67,
/// 83, 100, 117, 133, 150; ruling 93).
pub fn shown_ms(l: u32) -> u32 {
    (l * 50 + 1) / 3
}

/// One member of a finished match (lobby slot).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct MemberIn {
    pub slot: u8,
    /// whole-session round trip p50 and p99.5 of the lobby room (ms)
    pub p50_ms: f64,
    pub q_ms: f64,
    /// that history's length and its in-match part (s)
    pub hist_s: f64,
    pub match_s: f64,
    /// SLOWLOG: summed wait the room spent on this member, in every judged
    /// window and in the slow ones (ms), and how many of its waits were
    /// longer than one and than three DS frames
    pub wait_ms: f64,
    pub wait_slow_ms: f64,
    pub w1: u32,
    pub w3: u32,
    /// B15: inputs of this member the relay replaced
    pub subst: u64,
}

/// A finished match (one DataSharing session).
#[derive(Clone, Debug, Default, PartialEq)]
pub struct MatchIn {
    /// judged 10-s windows, and those below [`SLOW_RATIO`]
    pub judged: u32,
    pub slow: u32,
    pub secs: u32,
    /// highest L in force; the room's ceiling
    pub l_used: u32,
    pub ceiling: u32,
    pub late_fill: bool,
    pub members: Vec<MemberIn>,
}

/// [`recommend`]'s answer.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Rec {
    pub slow_pct: u32,
    pub wanted_l: u32,
    pub cause: &'static str,
    pub slots: Vec<u8>,
    pub rec_l: u32,
}

impl Rec {
    /// The wire summary (names filled in by the lobby).
    pub fn wire(&self, m: &MatchIn) -> MatchLcap {
        MatchLcap {
            secs: m.secs,
            slow_pct: self.slow_pct,
            l_used: m.l_used,
            l_max: m.ceiling,
            wanted_l: self.wanted_l,
            cause: self.cause.to_string(),
            slots: self.slots.clone(),
            names: Vec::new(),
            rec_l: self.rec_l,
            late_fill: m.late_fill,
        }
    }
}

/// The session rule's history margin (`relay::session_l`): 2 while the
/// shortest history is under 20 s, 1.5 while the room's match data is under
/// 60 s, else 1.
pub fn margin_k(shortest_hist_s: f64, room_match_s: f64) -> f64 {
    if shortest_hist_s < 20.0 {
        2.0
    } else if room_match_s < 60.0 {
        1.5
    } else {
        1.0
    }
}

/// A member's own need (DS frames, uncapped): the session rule on its
/// round trip.
pub fn member_l(m: &MemberIn, k: f64) -> u32 {
    dsseq::l_from_rtt_quantile_uncapped(m.p50_ms + k * (m.q_ms - m.p50_ms).max(0.0))
}

/// A spiky link (module doc).
pub fn spiky(m: &MemberIn, k: f64) -> bool {
    m.q_ms - m.p50_ms >= SPIKY_TAIL_MS || member_l(m, k) > CEIL_MAX
}

/// The recommendation for a finished match (module doc); `None` with fewer
/// than [`MIN_JUDGED`] judged windows.
pub fn recommend(x: &MatchIn) -> Option<Rec> {
    if x.judged < MIN_JUDGED {
        return None;
    }
    let slow_pct = ((x.slow as f64 * 100.0) / x.judged as f64).round().min(100.0) as u32;
    let ms: Vec<&MemberIn> = x.members.iter().filter(|m| m.hist_s >= HIST_MIN_S).collect();
    let shortest = ms.iter().map(|m| m.hist_s).fold(f64::INFINITY, f64::min);
    let room_match = ms.iter().map(|m| m.match_s).fold(0.0, f64::max);
    let k = margin_k(shortest, room_match);
    let need_of = |out: &dyn Fn(&MemberIn) -> bool| -> Option<u32> {
        ms.iter().filter(|m| !out(m)).map(|m| member_l(m, k)).max()
    };
    let wanted = need_of(&|_| false).unwrap_or(x.l_used).max(dsseq::L_MIN);
    // who held the room up
    let slow_waits: f64 = x.members.iter().map(|m| m.wait_slow_ms).sum();
    let blame = |m: &MemberIn| -> f64 {
        if x.late_fill {
            m.subst as f64
        } else if slow_waits > 0.0 {
            m.wait_slow_ms
        } else {
            m.wait_ms
        }
    };
    let mut ranked: Vec<&MemberIn> = x.members.iter().collect();
    ranked.sort_by(|a, b| blame(b).partial_cmp(&blame(a)).unwrap_or(std::cmp::Ordering::Equal).then(a.slot.cmp(&b.slot)));
    let total: f64 = ranked.iter().map(|m| blame(m)).sum();
    let minutes = (x.secs as f64 / 60.0).max(1.0 / 6.0);
    let troubled = if x.late_fill {
        ranked.first().map_or(false, |m| m.subst as f64 / minutes > LATE_OK_PER_MIN)
    } else {
        slow_pct >= SLOW_PCT_MIN
    };
    let mut suspects: Vec<&MemberIn> = Vec::new();
    if troubled && total > 0.0 {
        let s0 = blame(ranked[0]) / total;
        let s1 = ranked.get(1).map_or(0.0, |m| blame(m) / total);
        if s0 >= BLAME_ONE && s0 >= 2.0 * s1 {
            suspects.push(ranked[0]);
        } else if s0 + s1 >= BLAME_TWO && s1 >= BLAME_SECOND {
            suspects.push(ranked[0]);
            suspects.push(ranked[1]);
        }
        // a cause is a minority: when the suspects are everyone it is the network
        if suspects.len() >= ms.len() {
            suspects.clear();
        }
    }
    suspects.sort_by_key(|m| m.slot);
    let fit = |l: u32| l.clamp(CEIL_MIN, CEIL_MAX);
    // C-ISTEK (3.6): the request is never above the protocol's ceiling (L 9, 150 ms): "L = 16" is no L. The cause
    // still reads the unbounded need (`wanted > CEIL_MAX` is `network`).
    let mk = |cause: &'static str, slots: Vec<u8>, rec_l: u32| Rec { slow_pct, wanted_l: wanted.min(CEIL_MAX), cause, slots, rec_l };
    let spiky_slots: Vec<u8> = suspects.iter().filter(|m| spiky(m, k)).map(|m| m.slot).collect();
    let rest: Vec<&MemberIn> = suspects.iter().copied().filter(|m| !spiky(m, k)).collect();
    if x.late_fill {
        // the normal round trips: every spiky member left out, one frame of
        // headroom in a room with a spiky or a jittery link (JITTER_TAIL_MS)
        let headroom =
            u32::from(ms.iter().any(|m| spiky(m, k) || m.q_ms - m.p50_ms >= JITTER_TAIL_MS));
        let normal = ms.iter().filter(|m| !spiky(m, k)).map(|m| member_l(m, k)).max().map(|l| l + headroom);
        if !spiky_slots.is_empty() {
            return Some(mk("link", spiky_slots, fit(normal.unwrap_or(CEIL_MIN))));
        }
        let normal = normal.unwrap_or(wanted);
        if !rest.is_empty() {
            let slots: Vec<u8> = rest.iter().map(|m| m.slot).collect();
            if rest.iter().any(|m| member_l(m, k) > x.ceiling) {
                return Some(mk("ceiling", Vec::new(), fit(normal)));
            }
            return Some(mk("player", slots, fit(normal.min(x.ceiling.max(CEIL_MIN)))));
        }
        if troubled {
            // everyone replaced, nobody most: a higher ceiling serves them all when one exists
            if wanted > x.ceiling {
                return Some(if wanted <= CEIL_MAX { mk("ceiling", Vec::new(), wanted) } else { mk("network", Vec::new(), CEIL_MAX) });
            }
            return Some(mk("hiccup", Vec::new(), fit(normal.min(x.ceiling.max(CEIL_MIN)))));
        }
        if slow_pct >= SLOW_PCT_MIN {
            return Some(mk("hiccup", Vec::new(), fit(normal.min(x.ceiling.max(CEIL_MIN)))));
        }
        return Some(mk("none", Vec::new(), fit(normal)));
    }
    if !spiky_slots.is_empty() {
        let out = spiky_slots.clone();
        // CILA RV-1: lockstep keeps waiting for the spiky player, so a ceiling below the one in use would make the room
        // worse if he stays; the others' need only counts when it is above it. The text names him instead.
        let others = need_of(&|m| out.contains(&m.slot)).unwrap_or(CEIL_MIN);
        return Some(mk("link", spiky_slots, fit(others.max(x.ceiling))));
    }
    if slow_pct < SLOW_PCT_MIN {
        // smooth: the smallest ceiling the round trips need, never above the
        // one it was smooth with
        return Some(mk("none", Vec::new(), fit(wanted.min(x.ceiling.max(CEIL_MIN)))));
    }
    if wanted > x.ceiling {
        return Some(if wanted <= CEIL_MAX { mk("ceiling", Vec::new(), wanted) } else { mk("network", Vec::new(), CEIL_MAX) });
    }
    // slow inside the ceiling: a higher one does not help
    let keep = fit(wanted.max(x.l_used).min(x.ceiling.max(CEIL_MIN)));
    if !rest.is_empty() && rest.iter().all(|m| m.w1 > 0 && (m.w3 as f64) < 0.5 * m.w1 as f64) {
        return Some(mk("player", rest.iter().map(|m| m.slot).collect(), keep));
    }
    Some(mk("hiccup", Vec::new(), keep))
}

/// A member's whole-session round trip as the relay sends it to the lobby
/// with a match summary (ms, s; for [`live_l`]).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SlotRtt {
    pub slot: u8,
    pub p50_ms: u32,
    pub q_ms: u32,
    pub hist_s: u32,
    pub match_s: u32,
}

/// One present member for the live recommendation: the relay's session
/// history of the room (p50 and p99.5, with its length) or, without one,
/// the ping its app reports.
#[derive(Clone, Debug, PartialEq)]
pub struct LiveMember {
    pub slot: u8,
    pub p50_ms: f64,
    /// p99.5 of the session history; `None` = a reported ping only
    pub q_ms: Option<f64>,
    pub hist_s: f64,
    pub match_s: f64,
}

/// The live recommendation (DS frames, uncapped) and the member that sets
/// it; `None` without any member. A session history uses the session rule;
/// a reported ping (a median of a few lobby polls: no tail) gets a margin of
/// a quarter of itself, at least one DS frame.
pub fn live_l(members: &[LiveMember]) -> Option<(u32, u8)> {
    let hist: Vec<&LiveMember> = members.iter().filter(|m| m.q_ms.is_some() && m.hist_s >= HIST_MIN_S).collect();
    let shortest = hist.iter().map(|m| m.hist_s).fold(f64::INFINITY, f64::min);
    let room_match = hist.iter().map(|m| m.match_s).fold(0.0, f64::max);
    let k = margin_k(shortest, room_match);
    let f = 1000.0 / crate::DS_FRAME_HZ;
    let mut best: Option<(u32, u8)> = None;
    for m in members {
        let eff = match m.q_ms {
            Some(q) if m.hist_s >= HIST_MIN_S => m.p50_ms + k * (q - m.p50_ms).max(0.0),
            Some(_) => continue,
            None => m.p50_ms + (0.25 * m.p50_ms).max(f),
        };
        let l = dsseq::l_from_rtt_quantile_uncapped(eff);
        if best.map_or(true, |(b, s)| l > b || (l == b && m.slot < s)) {
            best = Some((l, m.slot));
        }
    }
    best
}

#[cfg(test)]
mod tests {
    use super::*;

    fn mem(slot: u8, p50: f64, q: f64) -> MemberIn {
        MemberIn { slot, p50_ms: p50, q_ms: q, hist_s: 600.0, match_s: 300.0, ..Default::default() }
    }

    fn room(members: Vec<MemberIn>, judged: u32, slow: u32, ceiling: u32) -> MatchIn {
        MatchIn { judged, slow, secs: judged * 10, l_used: ceiling, ceiling, late_fill: false, members }
    }

    #[test]
    fn stepper_values_and_ceiling() {
        let ms: Vec<u32> = (CEIL_MIN..=CEIL_MAX).map(shown_ms).collect();
        assert_eq!(ms, vec![33, 50, 67, 83, 100, 117, 133, 150]);
        assert_eq!(clamp_pick(1), 2);
        assert_eq!(clamp_pick(2), 2);
        assert_eq!(clamp_pick(3), 3);
        assert_eq!(clamp_pick(12), 9);
        assert_eq!(room_ceiling(None, 9), 5, "no pick: 83 ms even when the server allows more");
        assert_eq!(room_ceiling(Some(8), 9), 8);
        assert_eq!(room_ceiling(Some(8), 5), 5, "the server's own --l-max is the hard bound");
        assert_eq!(room_ceiling(Some(3), 5), 3);
        assert_eq!(room_ceiling(Some(2), 5), 2, "33 ms is below the bound");
        assert_eq!(room_ceiling(Some(2), 9), 2);
        assert_eq!(room_ceiling(None, 3), 3);
    }

    /// C-ISTEK (H-149): "L = 16" is no L. A member whose p99.5 sits at the top of the measuring range (256 ms) needs
    /// more than the protocol has; the request in the summary is 9, the cause is still `network`.
    #[test]
    fn the_request_never_exceeds_the_protocol_ceiling() {
        assert_eq!(member_l(&mem(3, 50.0, 256.0), 1.0), 16, "the need itself is not bounded");
        let r = recommend(&room(vec![mem(0, 40.0, 49.0), mem(3, 50.0, 256.0), mem(1, 24.0, 69.0)], 30, 15, 5)).unwrap();
        assert_eq!((r.wanted_l, r.rec_l), (9, 9), "{:?}", r);
        assert_eq!(r.cause, "network", "nobody to blame and 16 > 9: the connections are too far");
        let r = recommend(&room(vec![mem(0, 60.0, 250.0), mem(1, 65.0, 256.0)], 30, 15, 5)).unwrap();
        assert!(r.wanted_l <= CEIL_MAX && r.rec_l <= CEIL_MAX, "{:?}", r);
        assert_eq!(r.wanted_l, 9, "{:?}", r);
        assert_eq!(r.cause, "network", "{:?}", r);
        for late in [false, true] {
            let mut m = room(vec![mem(0, 40.0, 49.0), mem(1, 55.0, 300.0), mem(2, 50.0, 256.0)], 30, 20, 5);
            m.late_fill = late;
            let r = recommend(&m).unwrap();
            assert!(r.wanted_l <= CEIL_MAX && r.rec_l <= CEIL_MAX, "late {} {:?}", late, r);
            assert_eq!(r.wire(&m).wanted_l, r.wanted_l);
        }
    }

    #[test]
    fn too_short_has_no_summary() {
        assert_eq!(recommend(&room(vec![mem(0, 20.0, 30.0), mem(1, 25.0, 35.0)], 2, 0, 5)), None);
    }

    #[test]
    fn calm_room_keeps_the_smallest_ceiling() {
        let r = recommend(&room(vec![mem(0, 20.0, 30.0), mem(1, 25.0, 40.0), mem(2, 30.0, 45.0)], 30, 0, 5)).unwrap();
        assert_eq!((r.cause, r.rec_l, r.slow_pct), ("none", 4, 0), "{:?}", r);
        // smooth at 67 ms although the round trips would take 83: keep 67
        let r = recommend(&room(vec![mem(0, 20.0, 30.0), mem(1, 60.0, 70.0)], 30, 0, 4)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("none", 4));
    }

    /// LCAP33 (ruling 111): when every link is calm and short the smooth room is told 33 ms (L = 2).
    #[test]
    fn calm_short_links_recommend_33() {
        let r = recommend(&room(vec![mem(0, 2.0, 5.0), mem(1, 3.0, 6.0), mem(2, 4.0, 8.0)], 30, 0, 5)).unwrap();
        assert_eq!((r.cause, r.rec_l, r.slow_pct), ("none", 2, 0), "{:?}", r);
        assert_eq!(shown_ms(r.rec_l), 33);
        // a bit longer (10 ms): 33 ms still covers it (ceil((10 + 8) / 16.7) = 2)
        let r = recommend(&room(vec![mem(0, 6.0, 9.0), mem(1, 8.0, 10.0)], 30, 0, 5)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("none", 2), "{:?}", r);
        // one link needing 50 ms keeps the room at 50
        let r = recommend(&room(vec![mem(0, 3.0, 6.0), mem(1, 25.0, 28.0)], 30, 0, 5)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("none", 3), "{:?}", r);
    }

    /// 6 Nov: Ekin (p50 45, p99.5 ~132) held the room up; the rule wanted
    /// about 150+ ms for him. The summary names his link and keeps what the
    /// others need.
    #[test]
    fn one_spiky_link_is_named_not_covered() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 33.0, 45.0), mem(2, 41.0, 55.0), mem(6, 45.0, 132.0)];
        for m in ms.iter_mut() {
            m.wait_slow_ms = if m.slot == 6 { 9_000.0 } else { 300.0 };
            m.wait_ms = m.wait_slow_ms + 100.0;
        }
        let r = recommend(&room(ms, 30, 10, 5)).unwrap();
        assert_eq!(r.cause, "link");
        assert_eq!(r.slots, vec![6]);
        assert_eq!(r.rec_l, 5, "the others need L 4 (p99.5 55 ms), but lockstep never goes below the ceiling in use (5), and not 150 ms");
        assert!(r.wanted_l >= 9, "{:?}", r);
        assert_eq!(r.slow_pct, 33);
    }

    #[test]
    fn two_spiky_links_are_both_named() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(4, 40.0, 130.0), mem(3, 45.0, 140.0)];
        ms[2].wait_slow_ms = 3_800.0;
        ms[1].wait_slow_ms = 3_500.0;
        ms[0].wait_slow_ms = 700.0;
        let r = recommend(&room(ms, 30, 12, 5)).unwrap();
        assert_eq!((r.cause, r.slots.clone()), ("link", vec![3, 4]), "slots ascending");
        assert_eq!(r.rec_l, 5, "the other needs L 3, but the ceiling in use (5) is the floor in lockstep");
    }

    /// CILA RV-1: the Ekin room at 83 ms (L 5) was told "67 ms" (L 4); in lockstep a link recommendation never goes below
    /// the ceiling in use, and a higher need of the others still counts.
    #[test]
    fn lockstep_link_never_recommends_below_the_ceiling_in_use() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 33.0, 45.0), mem(6, 45.0, 132.0)];
        for m in ms.iter_mut() {
            m.wait_slow_ms = if m.slot == 6 { 9_000.0 } else { 300.0 };
            m.wait_ms = m.wait_slow_ms + 100.0;
        }
        let r = recommend(&room(ms.clone(), 30, 10, 5)).unwrap();
        assert_eq!((r.cause, r.slots.clone(), r.rec_l), ("link", vec![6], 5), "{:?}", r);
        assert_eq!(shown_ms(r.rec_l), 83);
        let r = recommend(&room(ms.clone(), 30, 10, 7)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("link", 7), "a ceiling of 7 stays 7: {:?}", r);
        let r = recommend(&room(ms.clone(), 30, 10, 3)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("link", 4), "the others need 4, above a ceiling of 3: {:?}", r);
        ms[1] = mem(1, 70.0, 100.0);
        let r = recommend(&room(ms, 30, 10, 3)).unwrap();
        assert!(r.rec_l > 4 && r.slots == vec![6], "the others' higher need still counts: {:?}", r);
    }

    /// A far but steady player (100 ms): a higher ceiling makes the room
    /// smooth, so that is the recommendation.
    #[test]
    fn a_steady_long_round_trip_raises_the_ceiling() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 100.0, 108.0)];
        ms[1].wait_slow_ms = 20_000.0;
        let r = recommend(&room(ms, 30, 30, 5)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("ceiling", 7), "{:?}", r);
    }

    #[test]
    fn everyone_far_beyond_150_is_the_network() {
        let mut ms = vec![mem(0, 150.0, 160.0), mem(1, 155.0, 165.0)];
        ms[0].wait_slow_ms = 1_000.0;
        ms[1].wait_slow_ms = 1_000.0;
        let r = recommend(&room(ms, 30, 30, 9)).unwrap();
        assert_eq!((r.cause, r.rec_l), ("network", 9));
    }

    /// Slow inside the ceiling, one member blamed with a short round trip
    /// and short, frequent waits: a slow device, not the ceiling.
    #[test]
    fn slow_device_is_a_player_cause() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 30.0, 40.0), mem(2, 28.0, 38.0)];
        ms[2].wait_slow_ms = 8_000.0;
        ms[2].w1 = 900;
        ms[2].w3 = 20;
        ms[0].wait_slow_ms = 200.0;
        let r = recommend(&room(ms.clone(), 30, 6, 5)).unwrap();
        assert_eq!((r.cause, r.slots.clone(), r.rec_l), ("player", vec![2], 5));
        // the same blame from rare long waits (everyone held at once, the last one released blamed): hiccups
        ms[2].w1 = 30;
        ms[2].w3 = 28;
        let r = recommend(&room(ms, 30, 6, 5)).unwrap();
        assert_eq!((r.cause, r.slots.clone(), r.rec_l), ("hiccup", vec![], 5));
    }

    /// B15 late fill: nobody slowed the room; the spiky player whose keys
    /// were replaced is named and left out of the need; a far steady player
    /// replaced all the time raises the ceiling.
    #[test]
    fn late_fill_sizes_on_the_normal_round_trip() {
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 41.0, 55.0), mem(6, 45.0, 132.0)];
        ms[2].subst = 5_600;
        ms[1].subst = 100;
        let mut x = room(ms.clone(), 60, 0, 5);
        x.late_fill = true;
        let r = recommend(&x).unwrap();
        assert_eq!((r.cause, r.slots.clone(), r.rec_l), ("link", vec![6], 5), "the others' L 4 plus a frame of headroom: {:?}", r);
        // the spiky one not replaced much: still left out of the need, the headroom stays
        ms[2].subst = 10;
        ms[1].subst = 12;
        let mut x = room(ms.clone(), 60, 0, 5);
        x.late_fill = true;
        let r = recommend(&x).unwrap();
        assert_eq!((r.cause, r.rec_l), ("none", 5));
        // a calm room: no headroom
        let mut x = room(vec![mem(0, 25.0, 35.0), mem(1, 41.0, 55.0)], 60, 0, 5);
        x.late_fill = true;
        assert_eq!(recommend(&x).unwrap().rec_l, 4);
        // a steady 100 ms player replaced all the time
        let mut ms = vec![mem(0, 25.0, 35.0), mem(1, 41.0, 55.0), mem(6, 100.0, 106.0)];
        ms[2].subst = 30_000;
        let mut x = room(ms, 60, 0, 5);
        x.late_fill = true;
        let r = recommend(&x).unwrap();
        assert_eq!((r.cause, r.rec_l), ("ceiling", 7), "{:?}", r);
    }

    #[test]
    fn live_from_history_and_pings() {
        assert_eq!(live_l(&[]), None);
        let h = |slot, p50, q| LiveMember { slot, p50_ms: p50, q_ms: Some(q), hist_s: 300.0, match_s: 200.0 };
        let p = |slot, ping| LiveMember { slot, p50_ms: ping, q_ms: None, hist_s: 0.0, match_s: 0.0 };
        assert_eq!(live_l(&[h(0, 20.0, 30.0), h(1, 30.0, 45.0)]), Some((4, 1)));
        // a newcomer's ping: 72 ms + 18 -> L 6
        assert_eq!(live_l(&[h(0, 20.0, 30.0), p(3, 72.0)]), Some((6, 3)));
        // LAN pings of a few ms: the native L
        assert_eq!(live_l(&[p(0, 2.0), p(1, 3.0)]), Some((2, 0)));
    }
}
