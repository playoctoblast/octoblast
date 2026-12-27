//! B9 (3.1, "Yavaslatan oyuncu uyarisi", ruling 101 "visible to everybody"):
//! a per-member indicator "this player slows the room", sent to the lobby and
//! listed to every app as the optional `LobbyPlayerExt.slow` (1 or 2; absent
//! = 0). Behind [`super::RelayConfig::slow_mark`] (`blt2-server --slow-mark
//! on|off`, default off); with it off no hook does anything and the relay is
//! byte-identical to the one before B9.
//!
//! **The criterion is not ping but who leaves the sets late.** It is read
//! from the SLOWLOG windows (`slowlog.rs`, 10 s, the `tick_ratio` windows):
//! the relay already attributes, per set, "the room waited for this member"
//! (the excess of the last input over one DS frame and over the second to
//! last). A steady slow link (72 ms round trip) is always the
//! last input, but only by a constant amount that L covers: it is credited no
//! wait and the room runs at full speed, so it is never marked. A spiky link
//! (Ekin, 44 ms) stalls the room now and then: it collects the waits and the
//! windows where the room speed falls below 0.95.
//!
//! **A hot window** of member a is one of
//! - *blamed*: the window's room speed (`ratio`, pauses skipped, only with
//!   [`super::LR_MIN_ACTIVE_US`] of activity) is below [`SPEED_HOT`], a is
//!   the member the room waited for longest, that wait is at least
//!   [`BLAME_MIN_US`] and at least half of everything the room waited in the
//!   window;
//! - *replaced* (only with late fill on, where the room no longer slows
//!   down and the same meaning becomes "this player's keys are being
//!   replaced"): at least [`SUBST_HOT`] of a's records were substituted in
//!   the window.
//!
//! A hot window is *severe* when the speed is below [`SPEED_SEVERE`] (blamed)
//! or [`SUBST_SEVERE`] records were substituted.
//!
//! **Hysteresis** (no flicker): the last three evidence windows are kept as
//! bits. Level 1 rises with two hot windows of the last three, or one severe
//! one; level 2 with three of three, or a severe one on top of another hot
//! one. It falls one level at a time: 2 -> 1 when at most one of the last
//! three is hot, and to 0 only after three windows in a row without a hot
//! one (a mark lasts at least 30 s after the last hot window). A window with
//! no evidence (no speed measured because the room paused, and no late fill)
//! changes nothing.
//!
//! **Everybody marked** (3.7 N-GECIKME, [`shown`]): then nobody is shown as
//! marked; the room is slow, not a player.
//!
//! The level is observation only: nothing the relay sends to the stations or
//! decides depends on it. The event [`super::RelayEvent::SlowMark`] goes to
//! the lobby (on change only), which lists it. Privacy: slot and level.

use super::Relay;
use crate::proto::wire::role;

/// A window below this room speed (the `tick_ratio` flag of the CLI) is slow.
pub const SPEED_HOT: f64 = 0.95;
/// ... and below this one severe.
pub const SPEED_SEVERE: f64 = 0.85;
/// The least summed wait (us) that makes a member the culprit of a window.
pub const BLAME_MIN_US: u64 = 500_000;
/// Substituted records per 10 s window that count as hot (about 1.7 % of a
/// window's ~600 records) / severe (10 %).
pub const SUBST_HOT: u64 = 10;
pub const SUBST_SEVERE: u64 = 60;
/// Windows kept in the hysteresis history.
const HIST: u32 = 3;

/// One window's evidence about the room, as the relay has it.
#[derive(Clone, Debug, Default)]
pub struct WinIn {
    /// room speed of the window (`tick_ratio`'s ratio) when it had enough
    /// activity, else None
    pub ratio: Option<f64>,
    /// summed wait the room had for each aid (SLOWLOG `wait_us`)
    pub wait_us: [u64; 8],
    /// substituted records per aid in this window; None without late fill
    pub subst: Option<[u64; 8]>,
}

#[derive(Clone, Copy, Debug, Default)]
struct Mem {
    /// last [`HIST`] evidence windows, bit 0 = newest, 1 = hot
    hist: u8,
    level: u8,
}

/// The marks of one DataSharing session (`RoomDs::mark`).
#[derive(Clone, Debug)]
pub struct MarkTracker {
    m: [Mem; 8],
    /// cumulative substitutions already counted, per aid
    subst_seen: [u64; 8],
    /// the "replaced" rule's hot / severe counts ([`SUBST_HOT`],
    /// [`SUBST_SEVERE`] unless `--slow-mark-subst` sets others: NET-L B9-3)
    subst_hot: u64,
    subst_severe: u64,
}

impl Default for MarkTracker {
    fn default() -> Self {
        MarkTracker::with_subst(SUBST_HOT, SUBST_SEVERE)
    }
}

impl MarkTracker {
    pub fn new() -> MarkTracker {
        MarkTracker::default()
    }

    /// NET-L (B9-3): a tracker whose "replaced" rule counts `hot` / `severe`
    /// substitutes per window ([`MarkTracker::new`]: 10 / 60).
    pub fn with_subst(hot: u64, severe: u64) -> MarkTracker {
        MarkTracker { m: [Mem::default(); 8], subst_seen: [0; 8], subst_hot: hot.max(1), subst_severe: severe.max(hot.max(1)) }
    }

    /// Level (0..=2) per aid.
    pub fn levels(&self) -> [u8; 8] {
        std::array::from_fn(|a| self.m[a].level)
    }

    /// Feed the cumulative substituted counts and turn them into a window's
    /// deltas.
    pub fn subst_delta(&mut self, total: &[u64; 8]) -> [u64; 8] {
        let mut d = [0u64; 8];
        for a in 0..8 {
            d[a] = total[a].saturating_sub(self.subst_seen[a]);
            self.subst_seen[a] = total[a];
        }
        d
    }

    /// Evaluate one window. `active[a]`: the aid takes part in the session.
    /// True when a level changed.
    pub fn window(&mut self, w: &WinIn, active: &[bool; 8]) -> bool {
        if w.ratio.is_none() && w.subst.is_none() {
            return false; // no evidence either way: hold
        }
        let total: u64 = w.wait_us.iter().sum();
        // the culprit of a slow window: the member the room waited for most
        let top = {
            let mut best = None::<(usize, u64)>;
            let mut tie = false;
            for a in 0..8 {
                let x = w.wait_us[a];
                match best {
                    Some((_, b)) if x < b => {}
                    Some((_, b)) if x == b => tie = true,
                    _ => {
                        best = Some((a, x));
                        tie = false;
                    }
                }
            }
            best.filter(|(_, x)| !tie && *x >= BLAME_MIN_US && *x * 2 >= total).map(|(a, _)| a)
        };
        let mut changed = false;
        for a in 0..8 {
            if !active[a] {
                // left or never joined: its mark goes with it
                if self.m[a].level != 0 {
                    changed = true;
                }
                self.m[a] = Mem::default();
                continue;
            }
            let mut hot = false;
            let mut severe = false;
            if let Some(r) = w.ratio {
                if r < SPEED_HOT && top == Some(a) {
                    hot = true;
                    severe |= r < SPEED_SEVERE;
                }
            }
            if let Some(s) = &w.subst {
                if s[a] >= self.subst_hot {
                    hot = true;
                    severe |= s[a] >= self.subst_severe;
                }
            }
            let m = &mut self.m[a];
            m.hist = ((m.hist << 1) | hot as u8) & ((1u8 << HIST) - 1);
            let n = m.hist.count_ones();
            let up = if n == HIST || (severe && n >= 2) {
                2
            } else if n >= 2 || severe {
                1
            } else {
                0
            };
            let before = m.level;
            if up > m.level {
                m.level = up;
            } else if n == 0 {
                m.level = 0;
            } else if m.level == 2 && n <= 1 {
                m.level = 1;
            }
            changed |= m.level != before;
        }
        changed
    }
}

/// N-GECIKME (3.7): the levels the players are shown. A mark names one player
/// who stands out; when it falls on everybody at the same moment, the room (its
/// delay, the network, the server) is slow, not a player, and nobody is marked.
/// `live`: the players in the match (no statue, no virtual station). From four
/// players on, "everybody" is everybody but one: with late fill a set needs one
/// real input before its deadline exists, so the player nearest to the server is
/// hardly ever replaced (4 Dec live: 6 of 7 marked for 280 s, 7 of 7 for 310 s of
/// one 667 s match at L 3). The tracker's own levels are unchanged.
pub fn shown(levels: &[u8; 8], live: &[bool; 8]) -> [u8; 8] {
    let n = live.iter().filter(|x| **x).count();
    let m = (0..8).filter(|&a| live[a] && levels[a] > 0).count();
    if (n >= 2 && m == n) || (n >= 4 && m + 1 == n) {
        [0; 8]
    } else {
        *levels
    }
}

impl Relay {
    /// B9: called with every full tick window of a room's session (from
    /// `emit_windows`): feed the tracker.
    pub(super) fn slow_mark_window(&mut self, room_id: u32, ratio: Option<f64>, wait_us: [u64; 8]) {
        let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
            return;
        };
        let late_on = ds.seq.late_enabled();
        let mut active = [false; 8];
        let mut total = [0u64; 8];
        for a in 0..8u8 {
            if ds.seq.member_kj(a).is_some() {
                active[a as usize] = true;
                total[a as usize] = ds.seq.late_member(a).map_or(0, |m| m.substituted);
            }
        }
        let Some(mk) = ds.mark.as_deref_mut() else {
            return;
        };
        let subst = late_on.then(|| mk.subst_delta(&total));
        mk.window(&WinIn { ratio, wait_us, subst }, &active);
    }

    /// B9, from `poll`: a [`super::RelayEvent::SlowMark`] for every room whose
    /// marks (by lobby slot) changed since the last one.
    pub(super) fn slow_mark_poll(&mut self) {
        let mut ids: Vec<u32> = self.rooms.keys().copied().collect();
        ids.sort_unstable();
        for id in ids {
            let Some(r) = self.rooms.get_mut(&id) else { continue };
            let mut now_marks = [0u8; 8];
            if let Some((ds, mk)) = r.ds.as_ref().and_then(|d| d.mark.as_deref().map(|m| (d, m))) {
                let live = std::array::from_fn(|a| {
                    let a = a as u8;
                    ds.seq.member_kj(a).is_some() && !ds.seq.is_statue(a) && !ds.seq.is_driven(a)
                });
                let lv = shown(&mk.levels(), &live);
                for aid in 0..8usize {
                    if lv[aid] == 0 {
                        continue;
                    }
                    let slot = if aid == 0 {
                        (0..8).find(|&s| r.slot_role[s] == Some(role::PARENT))
                    } else {
                        r.assoc[aid].as_ref().map(|a| a.slot as usize)
                    };
                    if let Some(s) = slot.filter(|s| *s < 8) {
                        now_marks[s] = lv[aid];
                    }
                }
            }
            if now_marks != r.mark_sent {
                r.mark_sent = now_marks;
                self.events.push(super::RelayEvent::SlowMark { room: id, marks: now_marks });
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const ALL: [bool; 8] = [true; 8];

    fn win(ratio: f64, blame: usize, ms: u64) -> WinIn {
        let mut w = WinIn { ratio: Some(ratio), ..Default::default() };
        w.wait_us[blame] = ms * 1000;
        w
    }
    fn calm() -> WinIn {
        WinIn { ratio: Some(1.0), ..Default::default() }
    }

    #[test]
    fn two_hot_windows_raise_and_it_falls_after_three_calm() {
        let mut t = MarkTracker::new();
        t.window(&win(0.90, 3, 900), &ALL);
        assert_eq!(t.levels()[3], 0, "one mild hot window: nothing yet");
        t.window(&win(0.91, 3, 900), &ALL);
        assert_eq!(t.levels()[3], 1);
        t.window(&win(0.92, 3, 900), &ALL);
        assert_eq!(t.levels()[3], 2, "three in a row");
        // others never move
        assert!(t.levels().iter().enumerate().all(|(a, l)| a == 3 || *l == 0));
        // falls one level at a time and holds for 30 s
        t.window(&calm(), &ALL);
        assert_eq!(t.levels()[3], 2, "hist 110: two hot of three");
        t.window(&calm(), &ALL);
        assert_eq!(t.levels()[3], 1);
        t.window(&calm(), &ALL);
        assert_eq!(t.levels()[3], 0, "three calm windows in a row");
    }

    #[test]
    fn no_flicker_on_an_alternating_pattern() {
        let mut t = MarkTracker::new();
        let mut seen = Vec::new();
        for i in 0..20 {
            if i % 2 == 0 {
                t.window(&win(0.90, 2, 800), &ALL);
            } else {
                t.window(&calm(), &ALL);
            }
            seen.push(t.levels()[2]);
        }
        // hot, calm, hot, ...: once up it stays up (never drops to 0 in between)
        let first = seen.iter().position(|l| *l > 0).unwrap();
        assert!(seen[first..].iter().all(|l| *l > 0), "{:?}", seen);
        assert!(first <= 2, "{:?}", seen);
    }

    fn subst(a: usize, n: u64) -> WinIn {
        let mut s = [0u64; 8];
        s[a] = n;
        WinIn { ratio: Some(1.0), subst: Some(s), ..Default::default() }
    }

    /// NET-L B9-3: the "replaced" thresholds. As built (10 / 60) a member
    /// substituted 30 times a window (5 % of the sets: a good player in a
    /// late-fill room, live 26 Nov) is marked after two windows; with 60 /
    /// 300 only one substituted like the late player (>= 60) is.
    #[test]
    fn netl_subst_thresholds() {
        let mut t = MarkTracker::new();
        t.window(&subst(4, 30), &ALL);
        t.window(&subst(4, 30), &ALL);
        assert_eq!(t.levels()[4], 1);
        let mut t = MarkTracker::with_subst(60, 300);
        for _ in 0..6 {
            t.window(&subst(4, 30), &ALL);
        }
        assert_eq!(t.levels()[4], 0);
        t.window(&subst(4, 200), &ALL);
        t.window(&subst(4, 200), &ALL);
        assert_eq!(t.levels()[4], 1);
        let mut t = MarkTracker::with_subst(60, 300);
        t.window(&subst(2, 400), &ALL);
        assert_eq!(t.levels()[2], 1, "severe marks at once");
        // the defaults are the constants
        let (d, c) = (MarkTracker::new(), MarkTracker::with_subst(SUBST_HOT, SUBST_SEVERE));
        assert_eq!((d.subst_hot, d.subst_severe), (c.subst_hot, c.subst_severe));
    }

    #[test]
    fn a_severe_window_marks_at_once_and_a_fast_room_marks_nobody() {
        let mut t = MarkTracker::new();
        t.window(&win(0.70, 5, 3000), &ALL);
        assert_eq!(t.levels()[5], 1);
        // the room is fast: waits alone are not a reason (steady pacer or
        // a short hiccup)
        let mut t = MarkTracker::new();
        for _ in 0..6 {
            t.window(&win(0.99, 5, 3000), &ALL);
        }
        assert_eq!(t.levels(), [0; 8]);
    }

    #[test]
    fn blame_needs_the_longest_wait_a_minimum_and_half_of_all() {
        let mut t = MarkTracker::new();
        for _ in 0..3 {
            // slot 1 and 2 share the blame: neither has half
            let mut w = win(0.8, 1, 600);
            w.wait_us[2] = 600_000;
            w.wait_us[4] = 400_000;
            t.window(&w, &ALL);
            // a tie: nobody
            let mut w = win(0.8, 1, 700);
            w.wait_us[2] = 700_000;
            t.window(&w, &ALL);
            // too small a wait
            t.window(&win(0.8, 6, 200), &ALL);
        }
        assert_eq!(t.levels(), [0; 8]);
    }

    #[test]
    fn substitutions_count_when_late_fill_is_on() {
        let mut t = MarkTracker::new();
        let mut w = WinIn { ratio: Some(1.0), ..Default::default() };
        let mut s = [0u64; 8];
        s[4] = 12;
        w.subst = Some(s);
        t.window(&w, &ALL);
        assert_eq!(t.levels()[4], 0);
        t.window(&w, &ALL);
        assert_eq!(t.levels()[4], 1);
        s[4] = 80;
        w.subst = Some(s);
        t.window(&w, &ALL);
        assert_eq!(t.levels()[4], 2);
        // cumulative totals become per-window deltas
        let mut t = MarkTracker::new();
        let mut tot = [0u64; 8];
        tot[1] = 7;
        assert_eq!(t.subst_delta(&tot)[1], 7);
        tot[1] = 19;
        assert_eq!(t.subst_delta(&tot)[1], 12);
        assert_eq!(t.subst_delta(&tot)[1], 0);
    }

    /// N-GECIKME: everybody marked (from four players on: everybody but one) is the room, not a player
    #[test]
    fn everybody_marked_is_nobody_marked() {
        let live = |n: usize| -> [bool; 8] { std::array::from_fn(|a| a < n) };
        let lv = |m: usize| -> [u8; 8] { std::array::from_fn(|a| if a < m { 1 + (a % 2) as u8 } else { 0 }) };
        for (n, m, shown_) in [
            (1, 1, true),
            (2, 1, true),
            (2, 2, false),
            (3, 2, true),
            (3, 3, false),
            (4, 2, true),
            (4, 3, false),
            (4, 4, false),
            (7, 5, true),
            (7, 6, false),
            (7, 7, false),
            (8, 6, true),
            (8, 7, false),
        ] {
            assert_eq!(shown(&lv(m), &live(n)), if shown_ { lv(m) } else { [0; 8] }, "{} of {}", m, n);
        }
        // a member who is no player of the match (a statue, a virtual station) neither counts nor hides the rule
        let mut l = [2, 1, 1, 1, 0, 0, 0, 0];
        assert_eq!(shown(&l, &live(4)), [0; 8]);
        l[5] = 0;
        let mut who = live(6);
        who[4] = false;
        who[5] = false;
        assert_eq!(shown(&l, &who), [0; 8]);
        // the tracker keeps its levels: when the others recover, the one who stays marked is shown at once
        let mut t = MarkTracker::with_subst(60, 300);
        let all = WinIn { ratio: Some(0.8), subst: Some([400; 8]), ..Default::default() };
        t.window(&all, &live(4));
        t.window(&all, &live(4));
        assert_eq!(t.levels()[..4], [2; 4]);
        assert_eq!(shown(&t.levels(), &live(4)), [0; 8]);
        for _ in 0..3 {
            t.window(&WinIn { ratio: Some(1.0), subst: Some([0, 0, 400, 0, 0, 0, 0, 0]), ..Default::default() }, &live(4));
        }
        assert_eq!(shown(&t.levels(), &live(4)), [0, 0, 2, 0, 0, 0, 0, 0]);
    }

    #[test]
    fn a_window_without_evidence_holds_and_a_gone_member_loses_its_mark() {
        let mut t = MarkTracker::new();
        t.window(&win(0.70, 5, 3000), &ALL);
        assert_eq!(t.levels()[5], 1);
        for _ in 0..5 {
            assert!(!t.window(&WinIn::default(), &ALL));
        }
        assert_eq!(t.levels()[5], 1);
        let mut act = ALL;
        act[5] = false;
        assert!(t.window(&calm(), &act));
        assert_eq!(t.levels()[5], 0);
    }
}
