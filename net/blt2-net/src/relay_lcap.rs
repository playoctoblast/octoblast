//! v3.1 LCAP + B10 in the relay (`crate::lcap` has the rules): a room's own
//! key-delay ceiling, and the summary of every finished match for the
//! lobby. A child module of `relay` (like `slowlog`), so the hooks in
//! relay.rs and ladapt.rs stay one line each.
//!
//! - **Ceiling.** [`Relay::set_room_l_max`] (the lobby's
//!   `RelayCmd::SetRoomLMax`, right after the room's OpenRoom) gives a relay
//!   room its own `--l-max`, never above the relay's (the server's hard
//!   bound). [`Relay::l_policy_for`] is the policy every automatic-L decision
//!   of that room uses (the DS_OPEN choice, the background job, the round and
//!   live modes); a room without one uses the relay's policy, as before.
//! - **Summary** (`RelayConfig::match_summary`, blt2-server `--match-summary`,
//!   default on there; off in `RelayConfig::lan()`, so the relay tests and the
//!   LAN transcripts are unchanged). The SLOWLOG accumulators run (with or
//!   without the event log); every evaluated tick-ratio window is folded into
//!   [`DsAcc`] (judged, slow, the room's wait per member); at the session's
//!   DS_CLOSE [`Relay::lcap_closed`] builds a [`lcap::MatchIn`] with the
//!   members' whole-session round trips and late-fill replacements and sends
//!   the lobby [`RelayEvent::MatchLcap`] when `lcap::recommend` gives one.
//!   Events only: nothing the relay sends or decides changes.

use super::{LPolicy, Relay, RelayEvent, RoomDs, SESS_Q};
use crate::lcap::{self, MatchIn, MemberIn, SlotRtt};
use crate::proto::wire::role;

/// The per-session accumulator (by lobby slot).
#[derive(Clone, Debug, Default)]
pub struct DsAcc {
    pub judged: u32,
    pub slow: u32,
    pub wait_ms: [f64; 8],
    pub wait_slow_ms: [f64; 8],
    /// waits longer than one / than three DS frames, by slot
    pub w1: [u32; 8],
    pub w3: [u32; 8],
}

impl DsAcc {
    /// One evaluated window: `judged` (enough counted time), its ratio, and
    /// per member slot the room's summed wait (SLOWLOG blame, us) and its
    /// waits above one and three DS frames.
    pub fn window(&mut self, judged: bool, ratio: f64, waits: &[(u8, u64, u32, u32)]) {
        if !judged {
            return;
        }
        self.judged += 1;
        let slow = ratio < lcap::SLOW_RATIO;
        if slow {
            self.slow += 1;
        }
        for &(slot, us, w1, w3) in waits {
            if (slot as usize) < 8 {
                let ms = us as f64 / 1000.0;
                self.wait_ms[slot as usize] += ms;
                self.w1[slot as usize] += w1;
                self.w3[slot as usize] += w3;
                if slow {
                    self.wait_slow_ms[slot as usize] += ms;
                }
            }
        }
    }
}

impl Relay {
    /// LCAP: the relay room's own ceiling (the lobby's
    /// `RelayCmd::SetRoomLMax`), clamped to [L_MIN, the relay's own max].
    pub fn set_room_l_max(&mut self, room_id: u32, l_max: u32) {
        let bound = match self.cfg.l_policy {
            LPolicy::Auto { max, .. } => max,
            LPolicy::Fixed(_) => return,
        };
        if let Some(r) = self.rooms.get_mut(&room_id) {
            r.l_max = Some(l_max.clamp(crate::dsseq::L_MIN, bound));
        }
    }

    /// The L policy of a relay room: the relay's, with the room's own
    /// ceiling when it has one.
    pub fn l_policy_for(&self, room_id: u32) -> LPolicy {
        match (self.cfg.l_policy.clone(), self.rooms.get(&room_id).and_then(|r| r.l_max)) {
            (LPolicy::Auto { min, max, history_s }, Some(l)) => LPolicy::Auto { min, max: max.min(l).max(min), history_s },
            (p, _) => p,
        }
    }

    /// B10: the summary of a session that just closed (`ds` is already out
    /// of its room).
    pub(super) fn lcap_closed(&mut self, room_id: u32, ds: &RoomDs) {
        let Some(acc) = ds.lcap.as_deref() else {
            return;
        };
        let LPolicy::Auto { max, .. } = self.l_policy_for(room_id) else {
            return;
        };
        let Some(room) = self.rooms.get(&room_id) else {
            return;
        };
        let hist = self.sess_hist.get(&room.name);
        // B15: the members' replaced inputs (aid -> slot as lf_fields)
        let mut subst = [0u64; 8];
        for aid in 0..8u8 {
            let Some(m) = ds.seq.late_member(aid) else {
                continue;
            };
            let slot = if aid == 0 {
                (0..8).find(|&s| room.slot_role[s] == Some(role::PARENT))
            } else {
                room.assoc[aid as usize].as_ref().map(|a| a.slot as usize)
            };
            if let Some(s) = slot.filter(|s| *s < 8) {
                subst[s] += m.substituted;
            }
        }
        let mut members = Vec::new();
        let mut rtt = Vec::new();
        for slot in 0..8usize {
            let sh = hist.and_then(|h| h.slots[slot].as_ref());
            if room.slot_role[slot].is_none() && sh.is_none() {
                continue;
            }
            let mut m = MemberIn {
                slot: slot as u8,
                wait_ms: acc.wait_ms[slot],
                wait_slow_ms: acc.wait_slow_ms[slot],
                w1: acc.w1[slot],
                w3: acc.w3[slot],
                subst: subst[slot],
                ..Default::default()
            };
            if let Some(s) = sh {
                m.p50_ms = s.quantile_ms(0.5);
                m.q_ms = s.quantile_ms(SESS_Q);
                m.hist_s = s.total_us as f64 / 1e6;
                m.match_s = s.match_us as f64 / 1e6;
                rtt.push(SlotRtt {
                    slot: slot as u8,
                    p50_ms: m.p50_ms.round() as u32,
                    q_ms: m.q_ms.round() as u32,
                    hist_s: m.hist_s.round() as u32,
                    match_s: m.match_s.round() as u32,
                });
            }
            members.push(m);
        }
        let x = MatchIn {
            judged: acc.judged,
            slow: acc.slow,
            secs: acc.judged.saturating_mul((super::ladapt::TICK_WINDOW_US / 1_000_000) as u32),
            l_used: ds.tick.l_max,
            ceiling: max,
            late_fill: ds.seq.late_enabled(),
            members,
        };
        if let Some(rec) = lcap::recommend(&x) {
            let sum = rec.wire(&x);
            self.log(|| format!("room {} match summary {:?}", room_id, sum));
            self.events.push(RelayEvent::MatchLcap { room: room_id, sum, rtt });
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn windows_fold_by_slot() {
        let mut a = DsAcc::default();
        a.window(false, 0.5, &[(1, 9_000_000, 1, 1)]);
        assert_eq!(a.judged, 0, "an unjudged window counts for nothing");
        a.window(true, 0.99, &[(1, 1_000, 0, 0), (255, 5_000, 1, 0)]);
        a.window(true, 0.80, &[(1, 2_000, 0, 0), (3, 40_000, 2, 1)]);
        assert_eq!((a.judged, a.slow), (2, 1));
        assert_eq!((a.w1[3], a.w3[3]), (2, 1));
        assert_eq!(a.wait_ms[1], 3.0);
        assert_eq!(a.wait_slow_ms[1], 2.0);
        assert_eq!(a.wait_slow_ms[3], 40.0);
    }
}
