//! LCAP-KURAL (3.5, ruling 219; record LCAP-6): with late fill on, the
//! automatic L of a DS_OPEN follows the well-connected members only, unless
//! the room's ceiling was raised above the default. A child module of
//! `relay` (like `relay_lcap`), so the hook in relay.rs `choose_l` stays one
//! line. `RelayConfig::l_normal` (blt2-server `--l-normal on|off`, default
//! off): off = the relay before it, byte for byte.
//!
//! **The rule** (the room's ceiling `C` = the effective `--l-max` of its L
//! policy, [`Relay::l_policy_for`]; the ceiling stays a hard upper bound in
//! every case):
//! 1. `C <= 83 ms` (L 5, the default; 3.1 apps always send their stepper
//!    value, so an untouched default and an explicit 83 ms cannot be told
//!    apart: both count here) and 3. `C` lowered to 33-67 ms: the L is the
//!    one the *normal* members need, `min(today's L, clamp(N + 1 + f, 2, C))`,
//!    where `N` is the session rule over the normal members (below), `+ 1`
//!    the one DS frame of headroom the end-of-game recommendation adds in a
//!    room with a spiky link (`lcap::recommend`, `rec_l`), and `f` today's
//!    first-game step (`RelayConfig::l_first_step`, ruling 53 (3)) under the
//!    same condition as today. It is never above today's L.
//! 2. `C > 83 ms` (raised to 100-150 ms): today's rule, everyone counted.
//!
//! *Normal member* = exactly the notion of `lcap::recommend` (`rec_l`, the
//! "normal round trips" of B15 design §2.4): a member of the session rule
//! (whole-session history of the lobby room, at least 2 s) whose link is not
//! spiky by `lcap::spiky` with the session margin `k` (`lcap::margin_k` over
//! all of them): p99.5 less than [`crate::lcap::SPIKY_TAIL_MS`] (50 ms) above
//! its p50 and its own need at most 150 ms. A member that was slow at this
//! lobby room's previous DS_OPEN stays slow until its tail is
//! [`LK_HYST_MS`] under that bound (no flip-flop between games). `N` uses the
//! same p99.5 the session rule uses today (L9 may clip an isolated spike of a
//! short history).
//!
//! The rule does nothing (today's L, a note in the `why`) when late fill is
//! off, the policy is fixed or legacy, there is no session history yet,
//! nobody is slow, or everybody is (then nobody is "normal": today's rule).
//! The classification is taken once per DS_OPEN (L is fixed for the game,
//! as today); a member with less than 2 s of history is not classified and
//! only counts through today's L (the upper bound).

use super::Relay;
use crate::dsseq;
use crate::lcap::{self, MemberIn};

/// A member slow at the previous DS_OPEN of the lobby room stays slow until
/// its p99.5 is this much under [`lcap::SPIKY_TAIL_MS`] above its p50.
pub const LK_HYST_MS: f64 = 10.0;

/// One session-rule member as the rule sees it.
#[derive(Clone, Debug, PartialEq)]
pub struct LkMember {
    pub slot: u8,
    pub p50_ms: f64,
    /// the unclipped whole-session p99.5 (the classification, as `rec_l`)
    pub q_raw_ms: f64,
    /// the p99.5 the session rule uses (L9 may clip an isolated spike)
    pub q_ms: f64,
    pub total_s: f64,
    pub match_s: f64,
}

/// What [`decide`] found.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LkDecision {
    /// the slots counted as slow (bit per slot)
    pub slow: u8,
    /// the normal members' L (`N + 1 + f`, clamped to [min, ceiling]);
    /// `None` = the rule does not act (nobody or everybody slow)
    pub l_norm: Option<u32>,
    /// the final L: `min(today, l_norm)`, or today's
    pub l: u32,
}

/// Is `m` slow (module doc)? `was`: slow at the previous DS_OPEN.
pub fn is_slow(m: &LkMember, k: f64, was: bool) -> bool {
    let x = MemberIn { slot: m.slot, p50_ms: m.p50_ms, q_ms: m.q_raw_ms, ..Default::default() };
    lcap::spiky(&x, k) || (was && m.q_raw_ms - m.p50_ms >= lcap::SPIKY_TAIL_MS - LK_HYST_MS)
}

/// The rule for a room whose ceiling is at most the default (cases 1 and 3).
/// `today`: the L of today's rule; `prev_slow`: the slow bits of the
/// previous DS_OPEN; `first` + `first_step`: today's first-game step.
pub fn decide(ms: &[LkMember], prev_slow: u8, today: u32, min: u32, ceiling: u32, first: bool, first_step: u32) -> LkDecision {
    let none = |slow: u8| LkDecision { slow, l_norm: None, l: today };
    if ms.is_empty() {
        return none(prev_slow);
    }
    let shortest = ms.iter().map(|m| m.total_s).fold(f64::INFINITY, f64::min);
    let room_match = ms.iter().map(|m| m.match_s).fold(0.0, f64::max);
    let k = lcap::margin_k(shortest, room_match);
    let mut slow = 0u8;
    let mut need: Option<u32> = None;
    for m in ms {
        let bit = 1u8 << (m.slot & 7);
        if is_slow(m, k, prev_slow & bit != 0) {
            slow |= bit;
        } else {
            let n = dsseq::l_from_rtt_quantile_uncapped(m.p50_ms + k * (m.q_ms - m.p50_ms).max(0.0));
            need = Some(need.map_or(n, |x| x.max(n)));
        }
    }
    let Some(n) = need.filter(|_| slow != 0) else {
        return none(slow);
    };
    let ceiling = ceiling.min(dsseq::L_MAX).max(min);
    let mut l = (n + 1).clamp(min, ceiling);
    if first && first_step > 0 && l > dsseq::L_MIN && l < ceiling {
        l = (l + first_step).min(ceiling);
    }
    LkDecision { slow, l_norm: Some(l), l: today.min(l) }
}

impl Relay {
    /// The hook of `choose_l` (after today's rule): `(l, why)` unchanged when
    /// `cfg.l_normal` is off.
    pub(super) fn l_normal(
        &mut self,
        now: u64,
        room_id: u32,
        members: &[(u8, u64)],
        l: u32,
        why: String,
        min: u32,
        max: u32,
    ) -> (u32, String) {
        if !self.cfg.l_normal || !self.cfg.late_fill {
            return (l, why);
        }
        if max > lcap::CEIL_DEFAULT {
            return (l, format!("LK everyone: ceiling {} ms > 83 | {}", lcap::shown_ms(max), why));
        }
        let spike = self.cfg.l_spike_filter && self.sess_short(now, room_id, members);
        let Some((h, v)) = self.sess_members(now, room_id, members) else {
            return (l, format!("LK no history | {}", why));
        };
        let first = h.ds_opens == 0;
        let prev = h.lk_slow;
        let name = self.rooms.get(&room_id).map(|r| r.name.clone());
        let ms: Vec<LkMember> = v
            .iter()
            .map(|(slot, sh)| {
                let q = sh.quantile_ms(super::SESS_Q);
                LkMember {
                    slot: *slot,
                    p50_ms: sh.quantile_ms(0.5),
                    q_raw_ms: q,
                    q_ms: if spike { sh.spike_tail_ms(super::SESS_Q) } else { q },
                    total_s: sh.total_us as f64 / 1e6,
                    match_s: sh.match_us as f64 / 1e6,
                }
            })
            .collect();
        let d = decide(&ms, prev, l, min, max, first, self.cfg.l_first_step);
        if let Some(h) = name.and_then(|n| self.sess_hist.get_mut(&n)) {
            h.lk_slow = d.slow;
        }
        let slots: Vec<String> = (0..8u8).filter(|s| d.slow >> s & 1 != 0).map(|s| s.to_string()).collect();
        let why = match d.l_norm {
            Some(ln) => format!("LK normal L={} (normal {}, today {}; slow slots {}) | {}", d.l, ln, l, slots.join(","), why),
            None if d.slow == 0 => format!("LK nobody slow | {}", why),
            None => format!("LK all slow: today | {}", why),
        };
        (d.l, why)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn m(slot: u8, p50: f64, q: f64) -> LkMember {
        LkMember { slot, p50_ms: p50, q_raw_ms: q, q_ms: q, total_s: 600.0, match_s: 300.0 }
    }

    /// the m4 room of NET-L (long history, k = 1): B 22, C 41, D 20, E 39
    /// (calm tails) and the spiky A (p50 52, p99.5 160)
    fn m4() -> Vec<LkMember> {
        vec![m(0, 22.0, 26.0), m(1, 41.0, 45.0), m(2, 20.0, 24.0), m(3, 39.0, 44.0), m(4, 52.0, 160.0)]
    }

    #[test]
    fn case1_default_ceiling_follows_the_normal_members() {
        // today: A's 160 ms want 11, capped at 5
        let d = decide(&m4(), 0, 5, 2, 5, false, 1);
        // normal need: C 45 ms -> ceil(53 / 16.7) = 4; + 1 = 5: the ceiling
        assert_eq!(d, LkDecision { slow: 1 << 4, l_norm: Some(5), l: 5 });
        // a 2-player room: B 21 / 23 ms and A -> ceil(31 / 16.7) = 2; + 1 = 3 (50 ms), below the ceiling
        let d = decide(&[m(0, 21.0, 23.0), m(1, 52.0, 160.0)], 0, 5, 2, 5, false, 1);
        assert_eq!(d, LkDecision { slow: 0b10, l_norm: Some(3), l: 3 });
        // the first game of the lobby room: today's one-step rule on top (3 -> 4)
        let d = decide(&[m(0, 21.0, 23.0), m(1, 52.0, 160.0)], 0, 5, 2, 5, true, 1);
        assert_eq!(d.l, 4);
        // with the first step off (--l-first-step 0): 3
        assert_eq!(decide(&[m(0, 21.0, 23.0), m(1, 52.0, 160.0)], 0, 5, 2, 5, true, 0).l, 3);
    }

    #[test]
    fn case3_lowered_ceiling_is_a_hard_bound() {
        // 50 ms (L 3): the normal 4 + 1 is capped at 3; today is 3 already
        let d = decide(&m4(), 0, 3, 2, 3, false, 1);
        assert_eq!((d.l_norm, d.l), (Some(3), 3));
        // 33 ms (L 2)
        let d = decide(&m4(), 0, 2, 2, 2, false, 1);
        assert_eq!((d.l_norm, d.l), (Some(2), 2));
        // 67 ms (L 4), LAN-like normal members: 2 + 1 = 3 < 4
        let d = decide(&[m(0, 3.0, 6.0), m(1, 4.0, 8.0), m(2, 30.0, 140.0)], 0, 4, 2, 4, false, 1);
        assert_eq!((d.slow, d.l_norm, d.l), (0b100, Some(3), 3));
    }

    #[test]
    fn never_above_today_and_never_above_the_ceiling() {
        // a far steady member (p50 110) needs more than the spiky one: today
        // wins (the rule never raises L)
        let d = decide(&[m(0, 110.0, 118.0), m(1, 20.0, 75.0)], 0, 5, 2, 5, false, 1);
        assert_eq!(d.slow, 0b10);
        assert_eq!((d.l_norm, d.l), (Some(5), 5));
        let d = decide(&[m(0, 110.0, 118.0), m(1, 20.0, 75.0)], 0, 4, 2, 5, false, 1);
        assert_eq!(d.l, 4, "today's 4 is the upper bound");
        for today in 2..=5 {
            for ceil in 2..=5 {
                let d = decide(&m4(), 0, today.min(ceil), 2, ceil, false, 1);
                assert!(d.l <= today.min(ceil) && d.l >= 2, "{:?}", d);
            }
        }
    }

    #[test]
    fn nobody_slow_or_everybody_slow_is_today() {
        let calm = vec![m(0, 20.0, 30.0), m(1, 40.0, 60.0)];
        assert_eq!(decide(&calm, 0, 4, 2, 5, false, 1), LkDecision { slow: 0, l_norm: None, l: 4 });
        let all = vec![m(0, 30.0, 140.0), m(1, 52.0, 160.0)];
        assert_eq!(decide(&all, 0, 5, 2, 5, false, 1), LkDecision { slow: 0b11, l_norm: None, l: 5 });
        assert_eq!(decide(&[], 0, 5, 2, 5, false, 1).l, 5);
    }

    #[test]
    fn a_need_above_150_ms_is_slow_without_a_tail() {
        // p50 160: its own need is above 150 ms (lcap::spiky)
        let d = decide(&[m(0, 20.0, 24.0), m(1, 160.0, 170.0)], 0, 5, 2, 5, false, 1);
        assert_eq!((d.slow, d.l), (0b10, 3));
    }

    #[test]
    fn hysteresis_between_games() {
        // tail 45 ms above p50: not spiky (< 50) for a newcomer ...
        let r = vec![m(0, 20.0, 24.0), m(1, 30.0, 75.0)];
        assert_eq!(decide(&r, 0, 5, 2, 5, false, 1).slow, 0);
        // ... but slow last game: stays slow until the tail is under 40 ms
        assert_eq!(decide(&r, 0b10, 5, 2, 5, false, 1).slow, 0b10);
        let r2 = vec![m(0, 20.0, 24.0), m(1, 30.0, 69.0)];
        assert_eq!(decide(&r2, 0b10, 5, 2, 5, false, 1).slow, 0, "39 ms of tail: recovered");
        // a recovered member leaves the rule: nobody slow, today's L
        assert_eq!(decide(&r2, 0b10, 5, 2, 5, false, 1).l, 5);
    }

    /// The end-of-game recommendation (`lcap::recommend`, unchanged) and the
    /// rule agree: with late fill and a spiky member named (`link`), the
    /// recommended ceiling is `rec_l` = the normal members + 1 frame, and the
    /// rule's L in a room at or below 83 ms is `min(rec_l, ceiling)` (later
    /// games, no first step).
    #[test]
    fn rule_matches_the_end_of_game_recommendation() {
        let rooms: Vec<Vec<LkMember>> = vec![
            m4(),
            vec![m(0, 21.0, 23.0), m(1, 52.0, 160.0)],
            vec![m(0, 3.0, 6.0), m(1, 4.0, 8.0), m(2, 30.0, 140.0)],
        ];
        for ms in rooms {
            for ceiling in [2u32, 3, 4, 5, 9] {
                let x = lcap::MatchIn {
                    judged: 30,
                    slow: 0,
                    secs: 300,
                    l_used: ceiling,
                    ceiling,
                    late_fill: true,
                    members: ms
                        .iter()
                        .map(|y| MemberIn {
                            slot: y.slot,
                            p50_ms: y.p50_ms,
                            q_ms: y.q_raw_ms,
                            hist_s: y.total_s,
                            match_s: y.match_s,
                            // the spiky member is the one replaced (6 Nov / 26 Nov: 96-99 %)
                            subst: if y.q_raw_ms - y.p50_ms >= 50.0 { 17_000 } else { 10 },
                            ..Default::default()
                        })
                        .collect(),
                };
                let rec = lcap::recommend(&x).unwrap();
                assert_eq!(rec.cause, "link", "{:?}", rec);
                let d = decide(&ms, 0, ceiling, 2, ceiling, false, 1);
                if ceiling <= lcap::CEIL_DEFAULT {
                    assert_eq!(d.l, rec.rec_l.min(ceiling), "ceiling {}: {:?} {:?}", ceiling, d, rec);
                }
            }
        }
    }

    // ------------------------------------------------ through the relay

    use crate::relay::{LPolicy, RelayConfig};
    use crate::rng::Rng;

    fn relay(l_normal: bool, late_fill: bool) -> Relay {
        let mut cfg = RelayConfig::dedicated();
        cfg.l_policy = LPolicy::auto(9);
        cfg.late_fill = late_fill;
        cfg.l_normal = l_normal;
        Relay::new_seeded(cfg, 7)
    }

    /// A started lobby room whose slots have `secs` of whole-session history:
    /// `(slot, p50 ms, spiky)`; a spiky link adds +100..200 ms for 0.2 s
    /// about every 10 s (L26-like: p99.5 well above p50 + 50 ms).
    fn room(r: &mut Relay, name: &str, slots: &[(u8, u32, bool)], secs: u64, ceiling: Option<u32>) -> (u32, Vec<(u8, u64)>, u64) {
        let id = r.open_room(0, name, &[], 3_600_000_000, false);
        {
            let room = r.rooms.get_mut(&id).unwrap();
            room.started = true;
            for &(s, _, _) in slots {
                room.slot_role[s as usize] = Some(if s == 0 { crate::proto::wire::role::PARENT } else { crate::proto::wire::role::CHILD });
            }
        }
        if let Some(c) = ceiling {
            r.set_room_l_max(id, c);
        }
        let mut rng = Rng::new(11);
        let t0 = 1_000_000u64;
        let n = secs * 30;
        for i in 0..n {
            let t = t0 + i * 33_333;
            for &(s, p50, spiky) in slots {
                let mut rtt = p50 * 1000 + rng.below(3000) as u32;
                if spiky && (i % 300) < 6 {
                    rtt += 100_000 + rng.below(100_000) as u32;
                }
                r.note_sess_rtt(t, id, s, i as u32 + 1, rtt, i > n / 3);
            }
        }
        let members: Vec<(u8, u64)> = slots.iter().map(|x| (x.0, 0)).collect();
        (id, members, t0 + n * 33_333)
    }

    fn l_of(l_normal: bool, late: bool, slots: &[(u8, u32, bool)], ceiling: Option<u32>, opens: u32) -> (u32, String) {
        let mut r = relay(l_normal, late);
        let (id, members, t) = room(&mut r, "LK", slots, 300, ceiling);
        if let Some(h) = r.sess_hist.get_mut("LK") {
            h.ds_opens = opens;
        }
        r.choose_l(t, id, &members)
    }

    const TWO: [(u8, u32, bool); 2] = [(0, 20, false), (1, 40, true)];
    const FOUR: [(u8, u32, bool); 4] = [(0, 20, false), (1, 40, true), (2, 21, false), (3, 22, false)];

    #[test]
    fn relay_case1_default_ceiling() {
        for slots in [&TWO[..], &FOUR[..]] {
            let (off, why_off) = l_of(false, true, slots, Some(5), 1);
            let (on, why_on) = l_of(true, true, slots, Some(5), 1);
            assert_eq!(off, 5, "today the spiky member pulls L to the ceiling: {}", why_off);
            // normal: 20-23 ms, k = 1 -> 2; + 1 = 3 (50 ms)
            assert_eq!(on, 3, "{}", why_on);
            assert!(why_on.starts_with("LK normal L=3") && why_on.contains("slow slots 1"), "{}", why_on);
            assert!(!why_off.contains("LK"), "{}", why_off);
            // the first game of the lobby room: today's first-game step on top
            let (first, why) = l_of(true, true, slots, Some(5), 0);
            assert_eq!(first, 4, "{}", why);
        }
    }

    #[test]
    fn relay_case2_raised_ceiling_is_today() {
        for c in [Some(6), Some(8), None] {
            let (off, why_off) = l_of(false, true, &FOUR, c, 1);
            let (on, why_on) = l_of(true, true, &FOUR, c, 1);
            assert_eq!(on, off, "{} / {}", why_on, why_off);
            assert!(off > 5, "{}", why_off);
            assert!(why_on.starts_with("LK everyone"), "{}", why_on);
        }
    }

    #[test]
    fn relay_case3_lowered_ceiling() {
        for (c, want) in [(4, 3), (3, 3), (2, 2)] {
            let (off, _) = l_of(false, true, &FOUR, Some(c), 1);
            let (on, why) = l_of(true, true, &FOUR, Some(c), 1);
            assert_eq!(off, c);
            assert_eq!(on, want, "{}", why);
        }
    }

    #[test]
    fn relay_flag_off_or_late_fill_off_is_unchanged() {
        for slots in [&TWO[..], &FOUR[..]] {
            for c in [Some(2), Some(3), Some(5), Some(7), None] {
                for opens in [0, 1, 3] {
                    let base = l_of(false, true, slots, c, opens);
                    assert_eq!(l_of(true, false, slots, c, opens), base, "late fill off: no LK at all");
                    assert_eq!(l_of(false, false, slots, c, opens), base);
                }
            }
        }
    }

    #[test]
    fn relay_nobody_or_everybody_slow_is_today() {
        let calm = [(0u8, 20u32, false), (1, 40, false), (2, 22, false)];
        let (off, _) = l_of(false, true, &calm, Some(5), 1);
        let (on, why) = l_of(true, true, &calm, Some(5), 1);
        assert_eq!(on, off);
        assert!(why.starts_with("LK nobody slow"), "{}", why);
        let all = [(0u8, 20u32, true), (1, 40, true)];
        let (off, _) = l_of(false, true, &all, Some(5), 1);
        let (on, why) = l_of(true, true, &all, Some(5), 1);
        assert_eq!(on, off);
        assert!(why.starts_with("LK all slow"), "{}", why);
    }

    #[test]
    fn relay_slow_host_and_members_without_history() {
        // the host (slot 0) is the slow one: the children set L (host
        // migration and K1 keep the slot, so the classification follows it)
        let host = [(0u8, 40u32, true), (1, 20, false), (2, 21, false)];
        let (on, why) = l_of(true, true, &host, Some(5), 1);
        assert_eq!(on, 3, "{}", why);
        assert!(why.contains("slow slots 0"), "{}", why);
        // a party / virtual slot (no relay session, no history) and a
        // watcher (no slot at all) are not classified: same L
        let mut r = relay(true, true);
        let (id, mut members, t) = room(&mut r, "LK", &FOUR, 300, Some(5));
        r.sess_hist.get_mut("LK").unwrap().ds_opens = 1;
        members.push((5, 0));
        let (l, why) = r.choose_l(t, id, &members);
        assert_eq!(l, 3, "{}", why);
    }

    #[test]
    fn relay_classification_is_kept_between_games() {
        let mut r = relay(true, true);
        let (id, members, t) = room(&mut r, "LK", &FOUR, 300, Some(5));
        r.sess_hist.get_mut("LK").unwrap().ds_opens = 1;
        let (l1, _) = r.choose_l(t, id, &members);
        assert_eq!((l1, r.sess_hist["LK"].lk_slow), (3, 0b10));
        // the next DS_OPEN (a rematch) gives the same answer
        let (l2, _) = r.choose_l(t + 11_000_000, id, &members);
        assert_eq!((l2, r.sess_hist["LK"].lk_slow), (3, 0b10));
        // flag off never writes the bits
        let mut r = relay(false, true);
        let (id, members, t) = room(&mut r, "LK", &FOUR, 300, Some(5));
        let _ = r.choose_l(t, id, &members);
        assert_eq!(r.sess_hist["LK"].lk_slow, 0);
    }

    #[test]
    fn short_history_uses_the_wider_margin() {
        // lobby only (< 20 s): k = 2. B 21 / 30: 21 + 18 = 39 -> 3; + 1 = 4
        let mut r = vec![m(0, 21.0, 30.0), m(1, 52.0, 160.0)];
        for x in r.iter_mut() {
            x.total_s = 10.0;
            x.match_s = 0.0;
        }
        let d = decide(&r, 0, 5, 2, 5, false, 1);
        assert_eq!((d.slow, d.l), (0b10, 4));
        // the L9-clipped tail is what N uses; the raw tail still classifies
        r[1].q_ms = 70.0;
        assert_eq!(decide(&r, 0, 5, 2, 5, false, 1).slow, 0b10);
    }
}
