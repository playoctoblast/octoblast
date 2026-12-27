//! The relay: "virtual air" for the game's local wireless (PLAN §2.2, §4).
//!
//! Sans-IO: drive it with [`Relay::on_datagram`] for every received UDP
//! datagram, [`Relay::poll`] for timers and [`Relay::flush`] after each batch;
//! send what [`Relay::take_out`] returns. The IO shell is `server.rs`.
//!
//! Responsibilities:
//! - sessions: HELLO (ticket, per-session HKDF keys), WELCOME, replay
//!   window, path validation with 3x anti-amplification, liveness
//!   (STALLED after 500 ms, dropped after T_drop);
//! - rooms: <= 8 stations, slot <-> session, the room's parent, bss_epoch,
//!   beacon cache per bss_epoch, association broker (holds ASSOC_REQ until
//!   the parent is in PARENT state of that epoch with entry open, up to
//!   T_connect), assoc_epoch per association, deauth on RESET/END;
//! - forwarding: WM_ROUND to every associated child (each child gets the
//!   round header plus only packets whose dest has its bit), WM_REPLY to the
//!   parent, epoch checks on everything, per-link queue flush (NOP
//!   tombstones) on DISASSOC;
//! - DataSharing: one [`Sequencer`] per room and ds_epoch, F-lane set
//!   delivery with a 64-set resend window, input acks;
//! - bounds: every length/aid/index is validated by the codec, then against
//!   the room state here. At most 512 R records are in flight per link
//!   (PROTOCOL.md §5); records beyond that wait in a relay-side backlog per
//!   session (FIFO, so order is kept) and enter the link as acks free the
//!   window. Per association the relay counts rounds sent to the child and
//!   replies received from it; a reply with no round outstanding is the
//!   child's violation and is not forwarded, so a child cannot fill the
//!   parent's queue. The backlog cap (16384 records / 8 MiB) is a memory
//!   safety valve sized above the compliant worst case (every child of a
//!   parent whose downlink is dead for T_drop, rounds at up to 6 per frame,
//!   PLAN §3.4 T_gate path); exceeding it disconnects that member;
//! - HELLO: the ticket id is looked up first (an unknown ticket costs one
//!   hash lookup and leaves no state), then a fixed-size per-IP table and a
//!   per-ticket bucket rate-limit the key derivation and tag check;
//! - epochs are scoped to the parent's session: when the parent session is
//!   replaced or lost the room's bss/ds epoch state is reset, so a
//!   restarted host runner may count from 1 again.
//! - K1 (PLAN §8.1 K1 entry, 2.0 ruling 29; `blt2-2.0/docs/WP4_K1.md`),
//!   behind `RelayConfig::k1_statue` (default [`K1_DEFAULT`]: on in TEST
//!   builds, off with the `live-release` feature): a **child** that is gone
//!   while it is a member of a running DataSharing session (silent for
//!   `k1_drop_us`, its BYE, its DISASSOC, a replaced or violating session)
//!   becomes a *statue* instead of ending the match: the parent is not told
//!   (no DISASSOC; a MEMBER_EVENT RESUMED undoes the STALLED it got), the
//!   association stays with the relay answering every WM_ROUND for it with
//!   an empty WM_REPLY (the ARM7 auto-reply with nothing queued), and the
//!   sequencer builds its record from the parent's record of the same set
//!   ([`Sequencer::set_statue`]). The slot cannot associate again while the
//!   statue stands (ASSOC_REQ -> REFUSED). The statue goes with the
//!   association: the parent's RESET/END (quit to the lobby), its own
//!   DISASSOC, or the parent's loss (which still ends the match natively).
//! - V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2, §11; stage 2),
//!   behind `RelayConfig::host_statue` (default [`HOSTMIG_DEFAULT`]: on in
//!   TEST builds, off with `live-release`) **and** per room
//!   ([`Relay::open_room_hostmig`]: the lobby turns it on only for a room
//!   whose creator's caps say `hostmig`; dev rooms follow the flag): the
//!   **parent** lost while it is a member of the room's running
//!   DataSharing session (silent for `k1_drop_us`, its BYE, a violation or
//!   queue cap, or a PARENT_STATE ENDED that arrives with DataSharing still
//!   open, i.e. with no RESET before it) becomes a *host statue* when at
//!   least `host_statue_min_live` live real children remain: the sequencer
//!   builds aid 0's record from the lead's record of the same set
//!   ([`Sequencer::set_host_statue`]); `started`, the cached beacon and every
//!   association stay; no PARENT_STATE LOST, no DS_CLOSE, no DISASSOC; the
//!   relay sends every live child an empty WM_ROUND every `FRAME_US` (the
//!   first in the same poll as the decision) and keeps pushing the cached
//!   beacon (also while such a parent is only stalled). The parent's ticket
//!   is retired: a later HELLO on it gets REJECT ROOM_CLOSED. A RESET always
//!   takes the native `deauth_all` path (the in-game Quit, HM-E4). A refused
//!   statue (fewer live children, no running session) takes today's
//!   `parent_gone`. Rooms without hostmig are byte-identical to before.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::net::{IpAddr, SocketAddr};

use crate::dsseq::{self, HaltReason, Sequencer};

/// V22 online party: the virtual stations (a child module, so the hooks
/// below stay one line each; re-exported as `crate::vstation`).
#[path = "vstation.rs"]
pub mod vstation;

/// U3I-7 (PLAN §8.1 ruling 53): tick-ratio measurement in the event log
/// and the mid-match L change modes (a child module, like `vstation`).
#[path = "ladapt.rs"]
pub mod ladapt;
pub use ladapt::LAdapt;

/// SLOWLOG (3.1): per-member `tick_member` records in the event log (a
/// child module, like `ladapt`).
#[path = "slowlog.rs"]
pub mod slowlog;
/// B9 (3.1): the "this player slows the room" mark per member, from the
/// SLOWLOG windows (a child module; off by default, `RelayConfig::slow_mark`).
#[path = "slowmark.rs"]
pub mod slowmark;
/// B15 late fill (PLAN §8.1 ruling 103): the deadline clocks (a child
/// module, like `vstation`; off by default, `RelayConfig::late_fill`).
#[path = "latefill.rs"]
pub mod latefill;
/// v3.1 LCAP + B10: a room's own ceiling and the match summary (a child
/// module, like `slowlog`; `crate::lcap` has the rules).
#[path = "relay_lcap.rs"]
pub mod relay_lcap;
/// LCAP-KURAL (3.5, ruling 219): the automatic L of a late-fill room from
/// its normal members (a child module; off by default, `RelayConfig::l_normal`).
#[path = "relay_lnormal.rs"]
pub mod lnormal;
/// SEY-5 (3.5): spectators on the dedicated server (a child module, like
/// `vstation`; off by default, `RelayConfig::spectate`).
#[path = "relay_spect.rs"]
pub mod spect;

/// K1 default: on in TEST builds (the 2.0 tree), off in a build with the
/// `live-release` feature until the user approves K1 for a live release
/// (PLAN §8.1 ruling 14). `blt2-server --k1 on|off` / `BLT2_K1=0|1` override.
pub const K1_DEFAULT: bool = !cfg!(feature = "live-release");
/// K1: a child member of a running DataSharing session is declared gone
/// after this much silence (instead of T_drop): below the game's match
/// mpLifeTime (5 s, SET_LIFETIME; m3b GATE_REPORT §3 G6), so the statue's
/// first WM_REPLY reaches the host before its own lifetime check would
/// disconnect the silent child. The outage tolerance stays ~4-5 s (PLAN §8 Q1).
pub const K1_DROP_US: u64 = 4_500_000;
/// K1-RACE (v2.2 polish 1): when a child becomes a statue, the relay answers
/// at most this many of its newest unanswered rounds at once (layer A keeps
/// at most W <= 32 rounds in flight, NDS_WMHLE_W; older rounds have completed
/// with a null entry for the stalled child).
pub const K1_CATCHUP_ROUNDS: u32 = 32;
/// V3-HOSTMIG F2 default (plan §4): on in TEST builds, off in a
/// `live-release` build. `blt2-server --hostmig on|off` / `BLT2_HOSTMIG`.
pub const HOSTMIG_DEFAULT: bool = !cfg!(feature = "live-release");
/// V3-HOSTMIG F2 (plan §11, HM-E5): live real children a host statue needs;
/// a 2-station room ends natively when its host drops.
pub const HOSTMIG_MIN_LIVE: usize = 2;
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::replaysim;
use crate::spect_wire;
use crate::rng::Rng;
use crate::stats::{Hist, HistSummary};
use crate::transport::*;

/// Slots of the per-IP HELLO rate-limit table (fixed memory).
pub const HELLO_IP_SLOTS: usize = 4096;
/// Per-session lobby history kept for automatic L: 65 s (PLAN §3.6 needs
/// at least 60 s), at most HIST_MAX datagrams. Measured rates (2.2 r1b
/// patch note): the host sends up to ~290-320 datagrams/s, the others
/// ~130-160/s. A child's 65 s (<= ~10,400) always fit; a host at its peak
/// rate reaches HIST_MAX after ~51-56 s, so its history then spans that
/// long rather than the full 60 s window (CILA2 R1-YORUM).
const HIST_US: u64 = 65_000_000;
/// M5 fix round: a slot without a live relay session still counts for the
/// automatic L when its parked history ends at most this long before the
/// room's newest sample (a runner between two WM INITIALIZEs).
const PARKED_RECENT_US: u64 = 15_000_000;
const HIST_MAX: usize = 16_384;
/// NET-L EQ-3 (`RelayConfig::l_bg_cap`): the shortest span (s) a member's
/// history held at [`HIST_MAX`] entries must cover to count as full (a host
/// at 290-320 datagrams/s spans ~51-56 s).
const L_BG_CAP_MIN_SPAN_S: f64 = 45.0;
/// Automatic L: at most this many lost-datagram rows per member in
/// `l_input` (stage 2 review of F4, R-1). Anyone holding the session keys
/// can make every datagram's seq jump by up to 99,999, and each history
/// entry would then ask for ~100 k synthetic rows (HIST_MAX entries: about
/// 38 GB). A real member sends at most ~290-320 datagrams/s (the host; the
/// others ~130-160/s, measured, 2.2 r1b patch note), so its 60 s window
/// holds at most ~19,200 seqs: losing more than HIST_MAX of them takes over
/// ~85% loss from the host for a whole minute, and a child (<= ~9,600) can
/// never reach it. Real histories are unchanged.
/// A gap that no longer fits the member's remaining budget is not filled
/// (as a gap of 100,000 or more never was).
pub const L_FILL_MAX: u32 = HIST_MAX as u32;
/// R-1c: the automatic L replays at most this many history rows (all
/// members); a larger input takes the RTT-quantile rule. A member's rows
/// are about the datagrams it sent in the 60 s window (a lost one is a row
/// too), so an honest room has at most ~85 k (8 players: parent <= ~320/s,
/// children <= ~160/s, measured) and could not reach this even with every
/// member at the parent's rate (~153 k). The largest input `l_input` can
/// build is 8 x (5 x HIST_MAX + L_FILL_MAX) = 786,432 rows, whose replay
/// cost ~3x an honest 8-player room's and ~70 MB more.
pub const L_REPLAY_ROWS_MAX: usize = 1 << 18;
/// R-1c: background L jobs handed out and not yet answered hold at most
/// this many input rows in all (a new job that does not fit is skipped, as
/// if it had run without a result: that room's cache stays as it is), and
/// each room has at most one job out at a time. ~1 M rows: ~32-64 MB; an
/// honest 8-player room's job has <= ~85 k.
pub const L_JOB_ROWS_MAX: usize = 1 << 20;
/// SEC1-12: how far ahead of the relay's clock a HELLO's `client_time_ms` may
/// be on the DEDICATED server (a friend's PC with a wrong time zone or a
/// drifted clock is common: 15 minutes). SEC5-REV-1: LAN mode has no bound
/// (the server is a player's own device and its clock is often the wrong
/// one: offline consoles, manual time), as in 3.1.
pub const HELLO_FUTURE_MS: u64 = 15 * 60 * 1000;
/// R-1b: one automatic L choice per room per this interval at DS_OPEN (on
/// the relay thread); a DS_OPEN inside it reuses the room's previous
/// choice. DS_OPEN is not rate limited otherwise, and every choice costs
/// a replay of the room's history. A real room opens DataSharing once per
/// match (a rematch opens a new relay room).
pub const L_OPEN_MIN_US: u64 = 10_000_000;
/// EQ-1 (3.5): a DS_OPEN whose member list differs from the one the room's
/// previous choice was made for (a station joined, left or reconnected)
/// reuses that choice only inside this shorter interval; with the same
/// members it is still `L_OPEN_MIN_US`.
pub const L_OPEN_CHANGED_MIN_US: u64 = 2_000_000;
/// R-1d: bytes of one automatic-L history entry (receive time, seq, RTT).
const HIST_ENTRY_BYTES: usize = std::mem::size_of::<(u64, u32, u32)>();
/// R-1d: the running total of history bytes only adds growth (a freed or
/// shrunk segment is not subtracted); a growth it refuses recounts the
/// exact total, at most this often (in between, the growth is refused).
const HIST_RECOUNT_US: u64 = 100_000;
/// R-1d: a record held on an R lane (relay-side backlog, the link's unacked
/// window) counts its encoded length plus this much for its own
/// allocations; a received record waiting in the link's reorder buffer
/// counts as `R_IN_REC_BYTES` (decoded, up to MAX_RECORD bytes of data).
const R_REC_OVERHEAD: usize = 256;
const R_IN_REC_BYTES: usize = 2 * MAX_RECORD + R_REC_OVERHEAD;

/// M8 close-out ruling 2 (F3), session L: per (lobby room name, slot) a
/// time-weighted RTT histogram over the whole session (the in-game lobby
/// plus every match so far in that lobby room; the lobby opens a new relay
/// room per game under the same name). 1 ms buckets; the last one holds
/// everything from `SESS_BUCKETS - 1` ms on (L_MAX is reached at 142 ms).
pub const SESS_BUCKETS: usize = 256;
/// A lobby room's session history is forgotten this long after its last
/// sample (and when more than `SESS_ROOMS_MAX` rooms are remembered, the
/// oldest goes first): at most 512 x 8 x 2 KB = 8 MB.
pub const SESS_TTL_US: u64 = 30 * 60 * 1_000_000;
pub const SESS_ROOMS_MAX: usize = 512;
/// One sample counts for the time since the slot's previous sample, at most
/// this much (a held burst after a Wi-Fi spike weighs as long as the spike
/// lasted); a gap longer than `SESS_GAP_RESET_US` (between two games) counts 0.
const SESS_WEIGHT_CAP_US: u64 = 500_000;
const SESS_GAP_RESET_US: u64 = 2_000_000;
/// C-ISTEK (3.6, H-149): in a DataSharing match a silence of the station's
/// uplink this long is a stall (the relay's own `t_stall_us` default, 500
/// ms; a match sends about 60 datagrams a second, so nothing in a match is
/// silent for that long). The datagram that ends it and the held burst right
/// after it (the backlog drains with round trips of the stall's length) are
/// the stall, not latency: they weigh nothing for `SESS_STALL_HOLD_US`.
/// Before this, a 1.3-s stall put 0.5 s of weight (the weight cap) in the
/// 255-ms bucket plus its drain, and six of them pinned the session p99.5 at
/// 256 ms -> a request of L = 16 for the rest of the lobby room (4 Dec live
/// night). A link that is slow all the time still counts: its datagrams keep
/// coming.
pub const SESS_STALL_US: u64 = 500_000;
pub const SESS_STALL_HOLD_US: u64 = 1_000_000;

/// v3.1 L9 (V3_SONRASI #3, ACIK_ISLER AIR30-L9 / DC-1): the first game of a
/// lobby room picks L from the in-game lobby's few seconds of history, where
/// one Wi-Fi spike alone holds the p99.5 (0.5 % of 10 s is 50 ms) and the
/// short-history margin then doubles it (4 Nov: a 23-ms player got 150 ms).
/// With `RelayConfig::l_spike_filter`, while the history is short (the
/// session rule's margin above 1) a member's spike counts only when another
/// moment of its history came close: the highest of its per-second RTT
/// maxima is an *isolated spike* when it is at least this much (one DS
/// frame) above every second outside the spike's own second and the two next
/// to it (a held burst may straddle a second boundary; two spikes less than
/// two seconds apart count as one). Then the spike's samples above that
/// outside maximum are left out: the session rule's p99.5 is the quantile of
/// the rest ([`SlotSessHist::spike_tail_ms`]) and the M5 replay's history
/// has them clipped to it ([`spike_clip_us`]). A spike seen again at another
/// moment, or a link that is always slow, keeps today's choice; so does a
/// long history (margin 1). Were the spike real at the lobby's rate, a calm
/// L stalls the room about as long as the p99.5 rule accepts anyway.
pub const SPIKE_ISOLATED_US: u32 = 16_715;

/// L9: the per-second maxima of a stream of samples in time order: the four
/// highest finished seconds (enough to find the highest outside the top
/// second and its two neighbours) and the current one.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct SecTop {
    /// (maximum, second), highest first, an equal one after the earlier;
    /// maximum 0 = empty (samples are > 0)
    pub top: [(u32, u64); 4],
    /// the current second's (maximum, second); maximum 0 = no sample yet
    pub cur: (u32, u64),
}

impl SecTop {
    fn insert(top: &mut [(u32, u64); 4], e: (u32, u64)) {
        if e.0 == 0 {
            return;
        }
        if let Some(p) = top.iter().position(|x| x.0 < e.0) {
            for k in (p + 1..4).rev() {
                top[k] = top[k - 1];
            }
            top[p] = e;
        }
    }

    /// One sample `v` (> 0) in second `sec` (not earlier than the last one's).
    pub fn add(&mut self, sec: u64, v: u32) {
        if self.cur.0 == 0 || sec != self.cur.1 {
            Self::insert(&mut self.top, self.cur);
            self.cur = (0, sec);
        }
        self.cur.0 = self.cur.0.max(v);
    }

    /// (the highest per-second maximum, the highest of the seconds more than
    /// one second away from it); 0 = none.
    pub fn top2(&self) -> (u32, u32) {
        let mut t = self.top;
        Self::insert(&mut t, self.cur);
        let i1 = t[0].1;
        let s2 = t[1..].iter().find(|e| e.0 > 0 && e.1.abs_diff(i1) >= 2).map_or(0, |e| e.0);
        (t[0].0, s2)
    }

    /// The isolated spike ([`SPIKE_ISOLATED_US`]): `Some((highest, outside
    /// maximum))`; `None` without one or without a second outside.
    pub fn isolated(&self) -> Option<(u32, u32)> {
        let (s1, s2) = self.top2();
        (s2 > 0 && s1 - s2 >= SPIKE_ISOLATED_US).then_some((s1, s2))
    }
}

/// L9: the clip level of a member's M5 history (short): `Some((top,
/// clip))` when its highest per-second RTT maximum `top` (us) is an isolated
/// spike ([`SecTop::isolated`] of the `(t_us, rtt_us)` samples in time
/// order, a second = `t_us / 1_000_000`); `None` otherwise.
pub fn spike_clip_us(samples: impl Iterator<Item = (u64, u32)>) -> Option<(u32, u32)> {
    let mut st = SecTop::default();
    for (t, r) in samples {
        st.add(t / 1_000_000, r);
    }
    st.isolated()
}
/// Opt-in RTT trace (`cfg.rtt_trace`): records kept between two drains by
/// the IO shell at most; more are counted in `rtt_trace_dropped`.
pub const RTT_TRACE_BUF_MAX: usize = 65_536;

/// U3I-7 tick ratio (the live raise, [`LAdapt::Live`], and the event log's
/// measurement, [`ladapt::tick_stats`]): the tick ratio of a running
/// DataSharing session is measured at the relay over `LR_WINDOW_US` --
/// the sets composed per frame period, over the gaps
/// between compositions of at most `LR_GAP_LONG_US` (longer gaps are the
/// game's own waits, such as the 36-39-frame peer wait at every round
/// start, or outages no L <= 9 can hide; they count neither way), and
/// without the game's shorter pauses (`LR_RELEASE_SETS`). In lockstep the
/// composition rate is every station's tick rate.
pub const LR_WINDOW_US: u64 = 10_000_000;
/// No window starts earlier than this after the DS_OPEN (the battle setup
/// right after it has its own 1-3-frame waits: 0.98-0.99 in the first 10-s
/// windows of a calm real game, until ~20 s) ...
pub const LR_SETTLE_OPEN_US: u64 = 20_000_000;
/// ... or after a raise (a fresh measurement at the new L).
pub const LR_SETTLE_RAISE_US: u64 = 5_000_000;
pub const LR_GAP_LONG_US: u64 = 200_000;
/// The game also pauses briefly on its own: ~11 frames at every round
/// transition and 3-6 frames in the battle setup (calm link, real game:
/// 0.975-0.98 in those 10-s windows). A delayed link gives back what it
/// held: the inputs it delayed arrive together, so a burst composition
/// follows its gap within a few sets. A pause of the game (or a station that
/// simply stepped late) gives nothing back. So a gap above 3 frames that no
/// burst follows within `LR_RELEASE_SETS` compositions is not counted.
pub const LR_RELEASE_SETS: usize = 6;
/// A window needs this much counted composition time.
pub const LR_MIN_ACTIVE_US: u64 = 6_000_000;
/// Below this ratio L is raised (M8 §7: the "real time" goal is >= 98 %).
pub const LR_RATIO: f64 = 0.98;
/// One window evaluation per room at most this often.
pub const LR_EVAL_US: u64 = 1_000_000;
/// A raise also needs this many *burst* compositions in the window (a set
/// composed less than `LR_BURST_US` after the previous one): the inputs a
/// held link or a station's catch-up after a hiccup releases together.
/// Only such transient delays are what a larger L absorbs; a station that
/// is simply slower than 60 Hz (CPU-bound, no catch-up) composes no bursts,
/// and more input delay would not make it faster.
pub const LR_MIN_BURSTS: u64 = 3;
pub const LR_BURST_US: u64 = 2_000;

/// Session history of one slot (see [`SESS_BUCKETS`]).
#[derive(Clone, Debug)]
pub struct SlotSessHist {
    /// time-weighted (us) RTT histogram, 1 ms buckets
    pub w_us: Vec<u64>,
    pub total_us: u64,
    /// part of `total_us` recorded while the station was in DataSharing
    pub match_us: u64,
    pub samples: u64,
    pub last_us: u64,
    /// C-ISTEK: samples in a match before this time are a stall's (and its
    /// held burst's), not latency: weight 0 ([`SESS_STALL_US`])
    pub stall_until_us: u64,
    /// C-ISTEK: stalls left out of the history
    pub stalls: u32,
    /// L9: per-second maxima of the weighted samples (bucket + 1, in ms the
    /// bucket's upper edge as [`SlotSessHist::quantile_ms`])
    pub sec: SecTop,
}

impl SlotSessHist {
    pub fn new() -> Self {
        SlotSessHist {
            w_us: vec![0; SESS_BUCKETS],
            total_us: 0,
            match_us: 0,
            samples: 0,
            last_us: 0,
            stall_until_us: 0,
            stalls: 0,
            sec: SecTop::default(),
        }
    }

    /// Add one RTT sample at `now` (weight = time since the previous one).
    /// C-ISTEK: in a match, a sample after a silence of [`SESS_STALL_US`] or
    /// more, and the ones in the [`SESS_STALL_HOLD_US`] after it, weigh 0.
    pub fn add(&mut self, now: u64, rtt_us: u32, in_match: bool) {
        let dt = now.saturating_sub(self.last_us);
        let mut w = if self.last_us == 0 || dt > SESS_GAP_RESET_US {
            0
        } else {
            dt.min(SESS_WEIGHT_CAP_US)
        };
        if in_match && self.last_us != 0 {
            if dt >= SESS_STALL_US {
                self.stall_until_us = now.saturating_add(SESS_STALL_HOLD_US);
                self.stalls = self.stalls.saturating_add(1);
            }
            if now < self.stall_until_us {
                w = 0;
            }
        }
        self.last_us = now;
        self.samples += 1;
        if w == 0 {
            return;
        }
        let b = ((rtt_us / 1000) as usize).min(SESS_BUCKETS - 1);
        self.w_us[b] += w;
        self.total_us += w;
        if in_match {
            self.match_us += w;
        }
        // L9: the second's highest bucket
        self.sec.add(now / 1_000_000, b as u32 + 1);
    }

    /// L9: the highest per-second maximum and the highest outside its second
    /// and the two next to it (ms, the buckets' upper edges as
    /// [`SlotSessHist::quantile_ms`]; 0 = none), the current second included.
    pub fn sec_top2_ms(&self) -> (f64, f64) {
        let (s1, s2) = self.sec.top2();
        (s1 as f64, s2 as f64)
    }

    /// L9: the tail of the session rule while its history is short: the
    /// time-weighted quantile `p`, unless the highest per-second maximum is an
    /// isolated spike ([`SPIKE_ISOLATED_US`] above every second outside its
    /// own and the two next to it) that holds it; then the quantile of the
    /// history without the spike's samples above that outside maximum `s2`
    /// (only the spike's moment reached them), at most `s2`.
    pub fn spike_tail_ms(&self, p: f64) -> f64 {
        let q = self.quantile_ms(p);
        let (s1, s2) = self.sec_top2_ms();
        if s2 > 0.0 && (s1 - s2) * 1000.0 >= SPIKE_ISOLATED_US as f64 && q > s2 {
            self.quantile_below_ms(p, s2 as usize)
        } else {
            q
        }
    }

    /// Time-weighted RTT quantile in ms (upper edge of the bucket).
    pub fn quantile_ms(&self, p: f64) -> f64 {
        self.quantile_below_ms(p, SESS_BUCKETS)
    }

    /// [`SlotSessHist::quantile_ms`] over the first `nb` buckets only (the
    /// samples below `nb` ms; L9).
    pub fn quantile_below_ms(&self, p: f64, nb: usize) -> f64 {
        let w = &self.w_us[..nb.min(SESS_BUCKETS)];
        let total: u64 = if nb >= SESS_BUCKETS { self.total_us } else { w.iter().sum() };
        if total == 0 {
            return 0.0;
        }
        let target = (total as f64 * p.clamp(0.0, 1.0)).ceil() as u64;
        let mut acc = 0u64;
        for (b, x) in w.iter().enumerate() {
            acc += *x;
            if acc >= target.max(1) {
                return (b + 1) as f64;
            }
        }
        w.len() as f64
    }
}

/// Session history of one lobby room (see [`SESS_BUCKETS`]).
#[derive(Clone, Debug, Default)]
pub struct RoomSessHist {
    pub slots: [Option<SlotSessHist>; 8],
    pub last_us: u64,
    /// DataSharing sessions opened so far under this lobby room
    pub ds_opens: u32,
    /// LCAP-KURAL: the slots `lnormal` counted as slow at the previous
    /// DS_OPEN (bit per slot; written only with `RelayConfig::l_normal`)
    pub lk_slow: u8,
}

/// The session rule's inputs for one member slot.
#[derive(Clone, Debug)]
pub struct SessMember {
    pub slot: u8,
    pub p50_ms: f64,
    pub q_ms: f64,
    pub total_s: f64,
    pub match_s: f64,
}

/// Session quantile and its margin (M8 close-out ruling 2):
/// - the time-weighted p99.5 of each member's whole-session RTT;
/// - while the history is short its tail is under-estimated, so the excess
///   over the median is stretched: x2 below 20 s of history (lobby only),
///   x1.5 below 60 s of the room's match data, x1 after that;
/// - L = `l_from_rtt_quantile` of the worst member (the slowest station
///   decides the waits), clamped to [min, max] (max <= L_MAX = 9).
/// A calm LAN (p50 3 ms, p99.5 6 ms) stays at the native L = 2 in every case.
pub const SESS_Q: f64 = 0.995;

/// N-GECIKME: `RelayConfig::l_first_steady_ms`. The steady players of the live
/// lobbies of 16 Dec had tails of 3 to 10 ms; 15 and 20 ms also took the step
/// from uneven Wi-Fi rooms, whose good players were then replaced more often.
pub const L_FIRST_STEADY_MS: f64 = 12.0;

pub fn session_l(members: &[SessMember], min: u32, max: u32) -> Option<(u32, String)> {
    if members.is_empty() {
        return None;
    }
    // the shortest member history, and the room's match data so far (a
    // station that joined late still has the lobby's samples)
    let shortest_total = members.iter().map(|m| m.total_s).fold(f64::INFINITY, f64::min);
    let room_match = members.iter().map(|m| m.match_s).fold(0.0, f64::max);
    let k = if shortest_total < 20.0 {
        2.0
    } else if room_match < 60.0 {
        1.5
    } else {
        1.0
    };
    let mut worst = 0.0f64;
    let mut parts = Vec::new();
    for m in members {
        let eff = m.p50_ms + k * (m.q_ms - m.p50_ms).max(0.0);
        worst = worst.max(eff);
        parts.push(format!(
            "slot{}:p50 {:.0}/p99.5 {:.0} ms@{:.0}s ({:.0}s match)",
            m.slot, m.p50_ms, m.q_ms, m.total_s, m.match_s
        ));
    }
    let raw = dsseq::l_from_rtt_quantile_uncapped(worst);
    let l = raw.clamp(min, max.min(dsseq::L_MAX));
    Some((
        l,
        format!(
            "session p99.5, margin x{} -> {:.0} ms -> L={}{} [{}]",
            k,
            worst,
            l,
            if raw > l { format!(" (wants {}, capped)", raw) } else { String::new() },
            parts.join(" ")
        ),
    ))
}

/// One RTT trace record (`cfg.rtt_trace`): every accepted datagram's RTT
/// sample, plus one marker per DataSharing open (`slot` = 255, `seq` = L).
#[derive(Clone, Copy, Debug)]
pub struct RttTraceRec {
    pub t_us: u64,
    pub room: u32,
    pub slot: u8,
    pub seq: u32,
    pub rtt_us: u32,
    pub in_ds: bool,
}

/// OutItem key flag for DS_SET items (low bits = set index).
pub const SET_KEY: u64 = 1 << 63;
/// OutItem key of the relay's DS_ACK (input ack).
pub const INPUT_ACK_KEY: u64 = 1 << 62;
/// M8: a gap/arrival kick makes due the oldest unacked sets that fill this
/// many datagrams (8 stations: 8 sets; 2 stations: every unacked set up to
/// `max_sets_per_flush`).
pub const KICK_DATAGRAMS: usize = 2;
/// M8: at most this many fill sets are offered per datagram (the station's
/// SACK covers 32 sets past its ack; a 2-station set is 79 bytes framed, so
/// about 14 fit one datagram).
pub const SET_FILL_MAX: usize = 32;
/// Temporary OutItem key of an owner item during one flush (low bits =
/// index), so an item the budget deferred can be kept (flush_session).
const REQUEUE_KEY: u64 = 1 << 61;
/// Owner items kept per session across flushes (beacon, STATS, echo
/// replies, control records); more is a stuck link: the rest is dropped.
const KEEP_ITEMS_MAX: usize = 64;

#[derive(Clone, Debug, PartialEq)]
pub enum LPolicy {
    Fixed(u32),
    /// Replay the members' lobby history (PLAN §3.6), L in [min, max]
    /// (max is clamped to [`dsseq::L_MAX`] = 9, the 150 ms protocol bound;
    /// the default max is [`dsseq::L_AUTO_MAX_DEFAULT`] = 5, 83 ms).
    Auto { min: u32, max: u32, history_s: f64 },
}

impl LPolicy {
    /// No added input delay: L = 2, the native DataSharing lag.
    pub const NATIVE: LPolicy = LPolicy::Fixed(dsseq::L_MIN);

    /// The default of every mode and of the binaries' `--l`: automatic input
    /// delay in every mode, LAN included (the user's decision, PLAN §8 Q2),
    /// capped at 83 ms (`dsseq::L_AUTO_MAX_DEFAULT` = 5; ruling 92, was 150
    /// ms / L_MAX = 9). Good links still get the native L = 2; `--l 2`
    /// forces native; `--l-max N` (up to 9) moves the ceiling.
    pub fn default_policy() -> LPolicy {
        LPolicy::auto(dsseq::L_AUTO_MAX_DEFAULT)
    }

    /// Automatic L up to `max` (clamped to L_MAX) from 60 s of history.
    pub fn auto(max: u32) -> LPolicy {
        LPolicy::Auto {
            min: dsseq::L_MIN,
            max: max.clamp(dsseq::L_MIN, dsseq::L_MAX),
            history_s: 60.0,
        }
    }
}

/// `--l` / `--l-max` of the binaries: `None` = [`LPolicy::default_policy`],
/// "auto" = automatic up to `l_max`, "N" = fixed (2 = native, no added
/// delay). Both are limited to [`dsseq::L_MAX`] (9 = 150 ms, PLAN §8); the
/// binaries pass `l_max` = [`dsseq::L_AUTO_MAX_DEFAULT`] (5 = 83 ms, ruling
/// 92) when `--l-max` is not given.
pub fn parse_l_policy(l: Option<String>, l_max: u32) -> Result<LPolicy, String> {
    if !(dsseq::L_MIN..=dsseq::L_MAX).contains(&l_max) {
        return Err(format!("--l-max must be in {}..={} (150 ms ceiling)", dsseq::L_MIN, dsseq::L_MAX));
    }
    match l.as_deref() {
        None => Ok(match LPolicy::default_policy() {
            LPolicy::Auto { .. } => LPolicy::auto(l_max),
            p => p,
        }),
        Some("auto") => Ok(LPolicy::auto(l_max)),
        Some(x) => match x.parse::<u32>() {
            Ok(n) if (dsseq::L_MIN..=dsseq::L_MAX).contains(&n) => Ok(LPolicy::Fixed(n)),
            _ => Err(format!("--l must be auto or {}..={} (150 ms ceiling)", dsseq::L_MIN, dsseq::L_MAX)),
        },
    }
}

#[derive(Clone, Debug)]
pub struct RelayConfig {
    pub mode: u8,
    pub t_drop_us: u64,
    pub t_stall_us: u64,
    pub t_connect_us: u64,
    pub link: LinkConfig,
    pub l_policy: LPolicy,
    pub beacon_push_us: u64,
    pub stats_push_us: u64,
    pub strict: bool,
    pub max_violations: u32,
    /// HELLOs per source IP: burst and refill per second.
    pub hello_burst: f64,
    pub hello_per_s: f64,
    /// v3 server30 (ruling 86): the per-source HELLO table is consulted.
    /// `blt2-server --abuse off` sets false (`crate::abuse`): only the
    /// per-ticket bucket (`hello_burst` / `hello_per_s` per ticket) stays.
    pub hello_per_ip: bool,
    /// SEC1-15 (3.5): the budget for HELLOs whose tag does not verify, per
    /// ticket (burst, refill per second). Charged only when a tag check
    /// FAILS (whatever the source address, SEC5-REV-3), and consulted
    /// (without charging) for every source: forged HELLOs naming a known
    /// `ticket_id` cannot drain the ticket's verified-HELLO bucket
    /// (`hello_burst` / `hello_per_s` now count verified HELLOs only) and the
    /// number of tag checks per ticket is bounded.
    pub hello_fail_burst: f64,
    pub hello_fail_per_s: f64,
    /// SEC1-12 (3.5): a HELLO whose `client_time_ms` is more than this many
    /// ms ahead of the relay's wall clock is refused (REJECT STALE_HELLO).
    /// `dedicated()` = [`HELLO_FUTURE_MS`]; `lan()` = 0 = off (SEC5-REV-1):
    /// a ticket holder can no longer park a far-future time to lock the
    /// seat's real player out. 0 turns the check off.
    pub hello_future_ms: u64,
    pub path_retry_us: u64,
    pub path_max_tries: u32,
    pub tick_us: u64,
    /// Sets sent per member per flush at most.
    pub max_sets_per_flush: usize,
    /// Each datagram that carries a new set also carries up to
    /// `set_redundancy - 1` older unacked sets (same datagram, no extra
    /// packets), so a burst of fewer than `set_redundancy` lost datagrams
    /// is repaired by the next datagram instead of after an RTT.
    pub set_redundancy: usize,
    /// M8 (faster DS_SET recovery after a relay -> station silence): after
    /// the `set_redundancy - 1` newest older sets, the rest of every
    /// datagram that carries a new set is filled with the station's other
    /// unacked, un-SACKed sets, least recently transmitted first (at most
    /// `SET_FILL_MAX`; only what fits in that datagram, it never adds a
    /// datagram). A silence longer than `set_redundancy` frames is then
    /// repaired by the first datagram after it instead of one RTT later.
    pub set_fill: bool,
    /// M8: a datagram from a station that arrives at least this long after
    /// its previous one (counter `ds_gap_kicks`), or -- with `set_fill` --
    /// any datagram from a station that has unacked sets, whose set ack has
    /// not moved for two frames and to which no set went for
    /// `ds_kick_after_us` (`ds_arrival_kicks`: it waits for a set and nothing
    /// new can be composed for it), makes its oldest unacked sets due at once
    /// (`ds_resend_gap`; as many as fill `KICK_DATAGRAMS` datagrams); the
    /// fill carries more where room is left.
    /// About one such datagram per frame period per station. 0 = off (both
    /// rules).
    pub ds_gap_kick_us: u64,
    /// M8: the DS_SET resend timer is max(2*SRTT, rto_min) << k with k at
    /// most this (was 3, i.e. up to 8x); a short cap keeps the timer near
    /// the link's RTT through a long outage.
    pub ds_backoff_max_shift: u32,
    /// M8: the arrival rule fires when no set went to the station for this
    /// long (default one DS frame minus 2 ms, so a waiting station gets the
    /// window about once per frame, at the cadence of its own datagrams).
    pub ds_kick_after_us: u64,
    /// Compute automatic L on a worker thread ahead of DS_OPEN
    /// (`take_l_jobs` / `set_l_result`); the IO shell sets this.
    pub async_l: bool,
    /// The automatic L's work and memory bounds (R-1, R-1b, R-1c), as
    /// config so an in-process server can shrink them (docs/V3_LANSRV.md
    /// RR-4); the defaults are [`L_FILL_MAX`] (lost-datagram rows per
    /// member in `l_input`), [`L_REPLAY_ROWS_MAX`] (history rows a replay
    /// takes; above it the RTT-quantile rule, also in each [`LJob`]),
    /// [`L_JOB_ROWS_MAX`] (input rows of the background jobs out) and
    /// [`L_OPEN_MIN_US`] (one choice per room per interval at DS_OPEN).
    pub l_fill_max: u32,
    pub l_replay_rows_max: usize,
    pub l_job_rows_max: usize,
    pub l_open_min_us: u64,
    /// Relay-side R backlog per session (records waiting for the link's R
    /// window): exceeding either bound disconnects that member (QUEUE_CAP).
    /// R-1d: 2 MiB (was 8 MiB); the largest backlog in all evidence is 330
    /// records (~0.36 MB), and a child unreachable for T_drop at 6 rounds
    /// per frame of full records backlogs ~1.4 MB.
    pub r_backlog_max: usize,
    pub r_backlog_max_bytes: usize,
    /// R-1d: all automatic-L histories together (live and parked, by
    /// allocated capacity) stay within this; a live history that would grow
    /// past it keeps its capacity and drops its oldest entry instead. An
    /// honest 8-player room holds at most ~4 MiB (8 seats, each a live and a
    /// parked segment of <= 256 KB), so 16 such rooms fit; the lobby's caps
    /// alone (64 rooms x 8 seats x 5 segments) would allow ~640 MiB.
    pub hist_bytes_max: usize,
    /// R-1d: all sessions' R lanes together (backlog, the link's unacked
    /// window and its reorder buffer; see `R_REC_OVERHEAD`) stay within
    /// this; above it the sessions holding the most are disconnected
    /// (QUEUE_CAP), largest first, until the rest holds at most 3/4 of it.
    /// Per session these are capped (2 MiB + 512 KB + 511 records), but the
    /// lobby allows 512 sessions. 48 MiB covers the honest worst (all 128
    /// players of 16 rooms in a simultaneous 4.5 s outage hold ~46 MiB of
    /// backlog before T_drop), and with the 64 MiB history cap and the
    /// R-1c L path (<= ~145 MiB) the whole process stays under MemoryMax.
    pub r_held_max: usize,
    pub log: bool,
    /// Tests only (M3b gate 7, `--hold-assoc N`): ASSOC_REQs are held until
    /// N children have one pending, then forwarded together in slot order,
    /// so the parent associates them in one frame with aids by slot -- the
    /// join pattern of the LLE golden e/fe4_2. 0 = off (default).
    pub assoc_batch: usize,
    /// M8 close-out ruling 2 (F3): with an automatic policy, L at every
    /// DS_OPEN is max(the M5 rule on the last 60 s, the session rule on the
    /// lobby room's whole history, [`session_l`]). false = the M5 rule only
    /// (`--l-policy legacy`, for A/B).
    pub l_session: bool,
    /// U3I-7 (PLAN §8.1 ruling 53): change L inside a running DataSharing
    /// session -- [`LAdapt::Off`] by default (measure, do not act; the
    /// tick ratio is still measured and logged), [`LAdapt::Round`] (one step
    /// at a round boundary, both directions, `ladapt` module doc) or
    /// [`LAdapt::Live`] (the 21 Oct raise, [`Relay::ds_l_raise`]: when a
    /// window's tick ratio is below [`LR_RATIO`] and it holds burst
    /// compositions, [`LR_MIN_BURSTS`], the target is max(L + 1, the session
    /// rule), at most the policy's max; applied at the next idle point with
    /// all-absent sets, never lowered). Only with an automatic policy.
    pub l_adapt: LAdapt,
    /// Round mode: up after a round below this tick ratio (with bursts),
    /// down after a round at or above `l_adapt_calm` with at most
    /// `l_adapt_calm_bursts` bursts.
    pub l_adapt_up: f64,
    pub l_adapt_calm: f64,
    pub l_adapt_calm_bursts: u64,
    /// U3I-7 (ruling 53 (3)): the first DS_OPEN of a lobby room has only the
    /// ~6-7 s in-game lobby of history, so with the session policy it takes
    /// this many steps more when its rule asks for more than the native
    /// L = 2 (a calm LAN stays at 2), at most the policy's max (<= 9).
    /// Later games keep the session rule. 0 = off.
    pub l_first_step: u32,
    /// N-GECIKME (3.7): with late fill on, the first game takes no step more
    /// when every member's link is steady: the p99.5 of its lobby history (no
    /// spike left out) less than this many ms above its p50. There the step
    /// only added a frame of delay (docs/v37/N-GECIKME.md: links of the live
    /// nights replayed through this relay). 0 = every first game takes the
    /// step, as before (`blt2-server --l-first-steady-ms`).
    pub l_first_steady_ms: f64,
    /// v3.1 L9: while the session rule's history is short (its margin above
    /// 1: the first game of a lobby room, and its rematches until the room
    /// has 60 s of match data and every member 20 s of history), a DS_OPEN
    /// leaves a member's isolated RTT spike out of both rules (the session
    /// rule's tail and the M5 replay's history; [`SPIKE_ISOLATED_US`]). With
    /// a long history the rules are unchanged. On by default;
    /// `blt2-server --l-spike-filter off` is the 3.0 rule.
    pub l_spike_filter: bool,
    /// U3I-7: measure every running session's tick ratio and write it to
    /// the event log (`tick_ratio`, `tick_round`, `tick_match`;
    /// observation only). On by default.
    pub tick_log: bool,
    /// Opt-in RTT trace (`--rtt-trace PATH` of the server): the relay keeps
    /// [`RttTraceRec`]s for the IO shell to drain. Off by default.
    pub rtt_trace: bool,
    /// K1: a child lost during a running match becomes a statue (module doc).
    pub k1_statue: bool,
    /// K1: silence after which a child DataSharing member is declared gone
    /// (min with `t_drop_us`); see [`K1_DROP_US`].
    pub k1_drop_us: u64,
    /// B15 late fill ([`latefill`], `--late-fill on|off`): a set closes at
    /// its deadline with substitutes for the late members instead of
    /// waiting for them. Off (default) = byte-identical to the relay before
    /// B15. `late_margin_us`: the deadline's margin (-5 ms); `late_stale`:
    /// the staleness cap in inputs (30); `late_rtt_k`: the RTT estimate is
    /// srtt + k * rttvar of the station's link (2.0).
    pub late_fill: bool,
    pub late_margin_us: i64,
    pub late_stale: u64,
    pub late_rtt_k: f64,
    /// NET-L (3.5, L26-3 / O8 + O9): `--late-log v2` writes the late-fill
    /// records as `late_fill2` / `late_fill_w2` (compact member rows with the
    /// window's substitutes, key age and lateness; 1024-byte lines; the
    /// windows under `tick_member`'s cap) instead of `late_fill` /
    /// `late_fill_w`. Off (default) =
    /// the records as before.
    pub late_log_v2: bool,
    /// NET-L (3.5, B9-3): B9's "replaced" rule counts a window hot / severe
    /// at this many substitutes of the member (`--slow-mark-subst H,S`;
    /// default [`slowmark::SUBST_HOT`], [`slowmark::SUBST_SEVERE`] = as
    /// before).
    pub slow_mark_subst: (u64, u64),
    /// NET-L (3.5, EQ-3 + L9-COMPUTE): `--l-bg-cap on`: a background L
    /// result also counts as computed on a full history when a member's
    /// lobby history is shorter than 59 s only because it holds HIST_MAX
    /// entries (a host at ~290 datagrams/s), so a DS_OPEN uses it instead
    /// of replaying the history on the relay thread. HIST_MAX itself (the
    /// R-1d memory bound) is unchanged. Off (default) = as before.
    pub l_bg_cap: bool,
    /// LCAP-KURAL (3.5, ruling 219; `--l-normal on`): with late fill on and
    /// the room's ceiling at most 83 ms, a DS_OPEN's automatic L follows the
    /// normal (not spiky) members only, never above today's L or the
    /// ceiling (`relay_lnormal.rs`). Off (default) = as before.
    pub l_normal: bool,
    /// v2.1 per-room event log (`crate::evlog`): records go to
    /// [`Relay::evlog`] at state transitions for the IO shell to drain.
    /// Observation only; off by default.
    pub evlog: bool,
    /// V22 online party (`crate::vstation`): virtual stations driven by an
    /// owner's PARTY_INPUT. Off = no WELCOME flag, PARTY_INPUT is an unknown
    /// record and the relay is byte-identical to the relay before V22.
    pub party: bool,
    /// V3-HOSTMIG F2: a parent lost while its DataSharing session runs
    /// becomes a host statue (module doc), in rooms opened with hostmig.
    /// Off = byte-identical to the relay before stage 2.
    pub host_statue: bool,
    /// V3-HOSTMIG F2: live real children (besides the parent) a host statue
    /// needs ([`HOSTMIG_MIN_LIVE`]).
    pub host_statue_min_live: usize,
    /// v3.1 NAME-SEAT: tell the lobby which lobby slot plays which DS aid
    /// ([`RelayEvent::SeatMap`], checked every poll, sent on change), so the
    /// apps put each name on its own bomber. Events only: no datagram
    /// changes. Off in `lan()` / `dedicated()` (the relay tests and the
    /// lansrv transcripts stay as they were); blt2-server turns it on
    /// (`--seat-map on|off`, default on).
    pub seat_map: bool,
    /// B9 (3.1, ruling 101): tell the lobby which member slows the room
    /// ([`RelayEvent::SlowMark`], on change), judged from the SLOWLOG
    /// windows (`slowmark.rs`). Needs `tick_log` (the windows). Events only:
    /// no datagram changes. Off by default everywhere
    /// (`blt2-server --slow-mark on|off`).
    pub slow_mark: bool,
    /// v3.1 B10 (`relay_lcap`): the summary of every finished match for the
    /// lobby ([`RelayEvent::MatchLcap`]); runs the SLOWLOG accumulators
    /// without the event log too. Events only. Off in `lan()` /
    /// `dedicated()`; blt2-server turns it on (`--match-summary on|off`,
    /// default on).
    pub match_summary: bool,
    /// SEY-5 (`blt2-server --spectate on|off`, dedicated mode only):
    /// spectator tickets, sessions and the room's set stream for them
    /// (`spect`). Off (default) = byte-identical to the relay before SEY-5.
    pub spectate: bool,
    /// REJOIN-1 (`blt2-server --rejoin on`, with `--spectate on`; `docs/v35/REJOIN-1.md`): the lobby may give a
    /// dropped player a returning-station ticket (`add_rejoiner`); its spectator session rebuilds the match and, at the
    /// live edge, drives its statue seat with its keys ([`crate::dsseq::Sequencer::rejoin_start`]). Off (default) =
    /// the relay before it, byte for byte (no such ticket exists; the REJOIN records stay protocol errors).
    pub rejoin: bool,
    /// BOT-1 (`blt2-server --takeover on`, with `--rejoin on`; `docs/v35/BOT-1.md`): the lobby may give a newcomer a
    /// takeover ticket (`add_rejoiner` with [`crate::spect_wire::TAKE_AID`]); at the live edge its TAKE_READY gets it the
    /// lowest free computer player's seat ([`crate::dsseq::Sequencer::take_seat`]). Off (default) = the relay before it,
    /// byte for byte (no such ticket; TAKE_READY is a protocol error).
    pub takeover: bool,
    /// 3.6 DURUM-ROLE (`blt2-server --seed on`, with `--rejoin on`; `docs/v36/DURUM-ROLE.md`): the lobby may give the match
    /// parent an uploader ticket and a newcomer a ticket that receives the round-start state (SPEC_SEED,
    /// `crate::seed_wire`); the relay keeps the room's newest base and J containers (`spect::seed`). Off (default) = the
    /// relay before it, byte for byte (no seed role exists; SPEC_SEED stays a protocol error).
    pub seed: bool,
    /// 3.7 P-LANCAST (`blt2-server --lan-cast on`, dedicated with `--spectate on`; `docs/v37/P-LANCAST.md`): the lobby may
    /// open a cast room (no members) and give the LAN host's app a source ticket whose session fills the room's spectator
    /// store (`spect::cast`). Off (default) = the relay before it, byte for byte (no source ticket exists; a cast record
    /// stays a protocol error).
    pub lan_cast: bool,
}

impl RelayConfig {
    pub fn lan() -> Self {
        RelayConfig {
            mode: mode::LAN,
            t_drop_us: 5_000_000,
            t_stall_us: 500_000,
            t_connect_us: 10_000_000,
            link: LinkConfig::default(),
            // see LPolicy::default_policy (Q2; ruling 92: auto up to L = 5)
            l_policy: LPolicy::default_policy(),
            beacon_push_us: 1_000_000,
            stats_push_us: 1_000_000,
            strict: false,
            max_violations: 32,
            hello_burst: 20.0,
            hello_per_s: 10.0,
            hello_per_ip: true,
            hello_fail_burst: 20.0,
            hello_fail_per_s: 10.0,
            hello_future_ms: 0,
            path_retry_us: 250_000,
            path_max_tries: 8,
            tick_us: 1_000,
            max_sets_per_flush: 16,
            set_redundancy: 4,
            set_fill: true,
            ds_gap_kick_us: 50_000,
            ds_backoff_max_shift: 1,
            ds_kick_after_us: crate::FRAME_US - 2_000,
            async_l: false,
            l_fill_max: L_FILL_MAX,
            l_replay_rows_max: L_REPLAY_ROWS_MAX,
            l_job_rows_max: L_JOB_ROWS_MAX,
            l_open_min_us: L_OPEN_MIN_US,
            r_backlog_max: 16_384,
            r_backlog_max_bytes: 2 << 20,
            hist_bytes_max: 64 << 20,
            r_held_max: 48 << 20,
            log: false,
            assoc_batch: 0,
            l_session: true,
            l_adapt: LAdapt::Off,
            l_adapt_up: 0.95,
            l_adapt_calm: 0.995,
            l_adapt_calm_bursts: 0,
            l_first_step: 1,
            l_first_steady_ms: L_FIRST_STEADY_MS,
            l_spike_filter: true,
            tick_log: true,
            rtt_trace: false,
            k1_statue: K1_DEFAULT,
            k1_drop_us: K1_DROP_US,
            late_fill: false,
            late_margin_us: latefill::LATE_MARGIN_US_DEFAULT,
            late_stale: dsseq::late::LATE_STALE_DEFAULT,
            late_rtt_k: latefill::LATE_RTT_K_DEFAULT,
            late_log_v2: false,
            slow_mark_subst: (slowmark::SUBST_HOT, slowmark::SUBST_SEVERE),
            l_bg_cap: false,
            l_normal: false,
            evlog: false,
            party: crate::vstation::PARTY_DEFAULT,
            host_statue: HOSTMIG_DEFAULT,
            host_statue_min_live: HOSTMIG_MIN_LIVE,
            seat_map: false,
            slow_mark: false,
            match_summary: false,
            spectate: false,
            rejoin: false,
            takeover: false,
            seed: false,
            lan_cast: false,
        }
    }

    pub fn dedicated() -> Self {
        RelayConfig {
            mode: mode::DEDICATED,
            hello_future_ms: HELLO_FUTURE_MS,
            ..Self::lan()
        }
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct RelayCounters {
    pub rx_dgrams: u64,
    pub rx_bytes: u64,
    pub tx_dgrams: u64,
    pub tx_bytes: u64,
    pub malformed: u64,
    /// v3: datagrams above MAX_DATAGRAM (also counted in `malformed`).
    pub oversized: u64,
    pub unknown_session: u64,
    pub bad_tag: u64,
    pub replayed: u64,
    pub hello_rx: u64,
    pub hello_ok: u64,
    pub hello_unknown_ticket: u64,
    pub hello_bad_tag: u64,
    pub hello_replay: u64,
    pub hello_stale: u64,
    pub hello_rate_limited: u64,
    pub hello_rejected: u64,
    pub hello_dev_nonprivate: u64,
    pub hello_retransmit: u64,
    pub sessions_created: u64,
    pub sessions_timeout: u64,
    pub sessions_left: u64,
    pub sessions_replaced: u64,
    pub sessions_violation: u64,
    pub sessions_room_closed: u64,
    pub violations: u64,
    pub record_errors: u64,
    pub path_migrations: u64,
    pub path_validated: u64,
    pub path_reverted: u64,
    pub amp_limited: u64,
    /// Owner items the budget/cap deferred, kept for a later datagram, and
    /// those dropped because KEEP_ITEMS_MAX already waited.
    pub items_kept: u64,
    pub items_dropped: u64,
    pub stale_epoch_drops: u64,
    pub rounds_rx: u64,
    pub rounds_fanout: u64,
    pub replies_fwd: u64,
    pub assoc_req: u64,
    pub assoc_ok: u64,
    pub assoc_fail: u64,
    pub assoc_timeout: u64,
    pub assoc_held: u64,
    /// OK ASSOC_RESPs the relay did not apply (request expired after
    /// T_connect, cancelled, or the child left meanwhile): the parent had
    /// already applied them, so it was sent a DISASSOC (M3a fix round 2).
    pub assoc_resp_unclaimed: u64,
    pub disassoc: u64,
    pub beacons_rx: u64,
    pub beacons_pushed: u64,
    pub ds_opened: u64,
    pub ds_closed: u64,
    /// M6 fix: graceful closes that carried the last composed set (DS_CLOSE
    /// FINAL), children that still missed sets up to it (drains started),
    /// drains that ended with every set acked / on their deadline (or a
    /// newer session), and the sets resent during drains.
    pub ds_close_final: u64,
    pub ds_drains: u64,
    pub ds_drains_done: u64,
    pub ds_drains_expired: u64,
    pub ds_drain_resent: u64,
    pub ds_halted: u64,
    pub ds_late_joins: u64,
    pub ds_sets_composed: u64,
    pub ds_sets_sent: u64,
    pub ds_sets_resent: u64,
    pub ds_resend_echo: u64,
    pub ds_resend_timer: u64,
    pub ds_resend_overdue: u64,
    pub ds_sets_redundant: u64,
    /// M8: redundant set copies sent by the fill (subset of
    /// `ds_sets_redundant`), and sets resent because a datagram from the
    /// station arrived after a gap (`ds_gap_kick_us`), and those gaps.
    pub ds_sets_fill: u64,
    pub ds_resend_gap: u64,
    pub ds_gap_kicks: u64,
    pub ds_arrival_kicks: u64,
    pub ds_inputs_rx: u64,
    pub ds_input_errors: u64,
    pub ds_window_overrun: u64,
    pub i1_asserts: u64,
    pub i2_asserts: u64,
    pub i3_asserts: u64,
    pub r_cap_violations: u64,
    /// R records that waited in a session's relay-side backlog because the
    /// link's R window (512) was full, and the largest backlog seen.
    pub r_backlogged: u64,
    pub r_backlog_peak: u64,
    /// WM_REPLYs with no round outstanding for that child (dropped; the
    /// child's violation).
    pub replies_without_round: u64,
    /// HELLOs refused by the per-ticket bucket (subset of hello_rate_limited).
    pub hello_ticket_limited: u64,
    /// Room epoch state reset because the parent session was replaced/lost.
    pub epoch_resets: u64,
    pub auto_l_runs: u64,
    pub auto_l_cached: u64,
    /// M5 fix round: a full background result not reused because the room's
    /// member list changed since its job.
    pub auto_l_cache_member_miss: u64,
    pub auto_l_last: u32,
    pub auto_l_ms_last: f64,
    /// M5: how the last automatic L was chosen (method and inputs).
    pub auto_l_why: String,
    pub echo_replies: u64,
    /// M3b: WM_REPLYs whose round is not newer than the child's previous
    /// reply, newer than the newest round fanned out to it, or older than
    /// the reply window (REPLY_WINDOW rounds): dropped, the child's
    /// violation (a compliant child answers each round once, in order,
    /// within T_drop).
    pub replies_out_of_order: u64,
    pub replies_out_of_window: u64,
    /// M3b: a child left by itself (DISASSOC from it, re-association, BYE)
    /// while WM_REPLYs of it were still queued for the parent: those were
    /// kept (delivered before the DISASSOC) instead of voided.
    pub child_leave_replies_kept: u64,
    /// M3b: beacon pushes skipped because the room's parent link is stalled.
    pub beacon_push_skipped_stalled: u64,
    /// K1: children turned into statues; WM_REPLYs the relay sent for them;
    /// ASSOC_REQs refused from a statue's slot; statues removed with their
    /// association; lost DataSharing members that could not become a statue
    /// (native halt instead; e.g. not a 32-byte record).
    pub k1_statues: u64,
    pub k1_ghost_replies: u64,
    pub k1_assoc_refused: u64,
    pub k1_statues_removed: u64,
    pub k1_fallback_native: u64,
    /// V22 online party (absent while all 0).
    #[serde(skip_serializing_if = "vstation::PartyCounters::is_zero")]
    pub party: vstation::PartyCounters,
    /// U3I-7 mid-session L changes (absent until there was one, or a live
    /// window was measured).
    #[serde(skip_serializing_if = "LAdaptCounters::is_zero")]
    pub l_adapt: LAdaptCounters,
    /// U3I-7 tick-ratio measurement (absent until a window was measured).
    #[serde(skip_serializing_if = "TickCounters::is_zero")]
    pub tick: TickCounters,
    /// V3-HOSTMIG F2 (absent while all 0).
    #[serde(default, skip_serializing_if = "HostmigCounters::is_zero")]
    pub hostmig: HostmigCounters,
    /// R-1d memory bounds (absent until one of them acted).
    #[serde(skip_serializing_if = "MemCounters::is_zero")]
    pub mem: MemCounters,
    /// B15 late fill (absent while all 0).
    #[serde(default, skip_serializing_if = "latefill::LateCounters::is_zero")]
    pub late_fill: latefill::LateCounters,
}

/// R-1d: how often the global memory bounds acted ([`RelayConfig::hist_bytes_max`],
/// [`RelayConfig::r_held_max`]).
#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct MemCounters {
    /// a live automatic-L history kept its capacity instead of growing
    pub hist_refused: u64,
    /// sessions disconnected (QUEUE_CAP) because all R lanes together held
    /// more than `r_held_max` (also counted in `r_cap_violations`)
    pub r_held_drops: u64,
}

impl MemCounters {
    pub fn is_zero(&self) -> bool {
        self.hist_refused == 0 && self.r_held_drops == 0
    }
}

/// V3-HOSTMIG F2 counters ([`RelayConfig::host_statue`]).
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct HostmigCounters {
    /// host statues made; refused (native path); parent ENDEDs with
    /// DataSharing open routed to the statue; statues ended because their
    /// DataSharing session closed
    pub statues: u64,
    pub refused: u64,
    pub ended_ds_open: u64,
    pub ended: u64,
    /// synthetic WM_ROUNDs (one per period) and their copies to children;
    /// children's replies to them (dropped)
    pub phantom_rounds: u64,
    pub phantom_round_copies: u64,
    pub phantom_replies: u64,
    /// cached beacon pushes kept while a DataSharing parent was stalled or
    /// under a statue
    pub beacons_kept: u64,
    /// HELLOs on a retired parent ticket (REJECT ROOM_CLOSED), ASSOC_REQs
    /// refused under a statue
    pub hello_retired: u64,
    pub assoc_refused: u64,
    /// the parent's last real flag2 differed from the frozen member set | 1
    pub flag2_mismatch: u64,
    /// RelayEvent::ParentLost sent to the lobby
    pub parent_lost: u64,
}

impl HostmigCounters {
    pub fn is_zero(&self) -> bool {
        *self == HostmigCounters::default()
    }
}

/// V3-HOSTMIG F2: a room's host statue (snapshot).
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct HostStatueSnap {
    /// the parent's slot, when (relay clock) and why it was lost
    pub slot: u8,
    pub since_us: u64,
    pub why: String,
    /// the frozen flag2 and the lead when it was made
    pub flag2: u8,
    pub lead: Option<u8>,
    /// synthetic rounds: period, the newest round number, the flags
    /// (the parent's last real round's), how many
    pub period_us: u64,
    pub round: u32,
    pub flags: u8,
    pub phantom_rounds: u64,
}

/// U3I-7 counters of the L change modes ([`RelayConfig::l_adapt`]).
#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct LAdaptCounters {
    /// live: tick-ratio windows measured, those below [`LR_RATIO`] (a raise
    /// was wanted), and those below it without bursts ([`LR_MIN_BURSTS`]:
    /// a station slower than 60 Hz, which a larger L does not help)
    pub windows: u64,
    pub wanted: u64,
    pub slow_no_bursts: u64,
    /// raises applied (live and round), all-absent sets inserted, the
    /// newest L after a change
    pub raises: u64,
    pub sets: u64,
    pub l_last: u32,
    /// live: the last measured window ratio, the lowest one, and how long
    /// the last raise waited for an idle point
    pub ratio_last: f64,
    pub ratio_min: f64,
    pub idle_wait_ms_last: f64,
    /// round: verdicts up / down (in every mode: what the round mode would
    /// do), lowerings applied, idle inputs they dropped, armed lowerings
    /// cancelled (an input due in the armed set was not idle), lowerings
    /// armed, and verdicts not applied at a boundary (not an idle point)
    pub round_up: u64,
    pub round_down: u64,
    pub lowers: u64,
    pub dropped: u64,
    pub lower_cancelled: u64,
    pub armed: u64,
    pub not_idle: u64,
}

impl LAdaptCounters {
    pub fn is_zero(&self) -> bool {
        self.windows == 0 && self.raises == 0 && self.lowers == 0 && self.round_up == 0 && self.round_down == 0
    }
}

/// U3I-7 tick-ratio measurement counters ([`RelayConfig::tick_log`]).
#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct TickCounters {
    /// windows written (any counted time) and judged (>= 6 s counted);
    /// the last and lowest judged ratio; judged windows below 0.95
    pub logged: u64,
    pub windows: u64,
    pub ratio_last: f64,
    pub ratio_min: f64,
    pub below95: u64,
    /// round boundaries judged, sessions summarised
    pub rounds: u64,
    pub matches: u64,
}

impl TickCounters {
    pub fn is_zero(&self) -> bool {
        self.logged == 0 && self.rounds == 0 && self.matches == 0
    }
}

/// U3I-7: a raise waiting for the next idle point.
#[derive(Clone, Debug)]
struct LRaisePending {
    target: u32,
    since: u64,
    ratio: f64,
    bursts: u64,
    why: String,
}

/// M3b: a child may answer only one of the newest REPLY_WINDOW rounds fanned
/// out to it (strictly increasing). At the lobby's ~240 rounds/s this is
/// ~6.4 s of rounds, more than T_drop (5 s): a compliant child that comes
/// back from an outage answers inside it. With 7 children the parent's link
/// can then hold at most 7 x 1536 = 10752 replies in flight, under the
/// backlog cap (16384), however a modified client times its replies (M3a
/// VERIFY_FINAL review item 2).
pub const REPLY_WINDOW: u32 = 1536;

#[derive(Clone, Debug, serde::Serialize, serde::Deserialize)]
pub struct SessionSnap {
    pub session_id: String,
    pub room: u32,
    pub slot: u8,
    pub role: u8,
    pub addr: String,
    pub validated: bool,
    pub srtt_us: u64,
    pub rttvar_us: u64,
    pub min_rtt_us: u64,
    pub rx_loss_ppm: u32,
    pub link: LinkStats,
    #[serde(default)]
    pub r_backlog: usize,
}

#[derive(Clone, Debug, serde::Serialize, serde::Deserialize)]
pub struct RoomSnap {
    pub room: u32,
    pub name: String,
    pub sessions: usize,
    pub bss_epoch: u32,
    pub associated: usize,
    pub ds_epoch: Option<u32>,
    pub ds_l: Option<u32>,
    pub ds_newest: Option<u64>,
    pub ds_halted: bool,
    pub ds_asserts: Option<dsseq::SeqAsserts>,
    pub ds_stats: Option<dsseq::SeqStats>,
    /// K1: aids that are statues (bitmap), and their slots.
    #[serde(default)]
    pub k1_statues: u16,
    #[serde(default)]
    pub k1_statue_slots: Vec<u8>,
    /// V22: the room's virtual stations (absent without party).
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub party: Vec<vstation::PartySnap>,
    /// V3-HOSTMIG F2: host migration is on for this room (absent when off),
    /// and its host statue (absent without one).
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub hostmig: bool,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub host_statue: Option<HostStatueSnap>,
}

#[derive(Clone, Debug, serde::Serialize, serde::Deserialize)]
pub struct RelaySnapshot {
    pub counters: RelayCounters,
    /// Time from receiving a datagram to sending the first transmission of
    /// what it caused (forwarded records, composed sets), microseconds.
    pub added_latency_us: HistSummary,
    /// Receive -> relay processing done (CPU part only, no send syscalls).
    #[serde(default)]
    pub processing_us: HistSummary,
    pub sessions: usize,
    pub rooms: usize,
    pub per_session: Vec<SessionSnap>,
    pub per_room: Vec<RoomSnap>,
    /// SEY-5: spectator counters (absent while all zero: `--spectate off`)
    #[serde(default, skip_serializing_if = "spect::SpectCounters::is_zero")]
    pub spect: spect::SpectCounters,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RelayEvent {
    RoomEmpty(u32),
    MemberState {
        room: u32,
        slot: u8,
        state: &'static str,
        rtt_ms: u32,
    },
    /// 3.5 VI-1: the session of `slot` ended with its own BYE (a deliberate, clean leave), not by silence or a
    /// violation. Sent just BEFORE the events that report the same drop (HostStatue, ParentLost, MemberState
    /// "gone"), so the lobby can word them. Never sent for a timeout.
    MemberLeft { room: u32, slot: u8 },
    /// V3-HOSTMIG F2 (hostmig rooms only): the parent in `slot` became a
    /// host statue; the match goes on for the others.
    HostStatue { room: u32, slot: u8 },
    /// V3-HOSTMIG F2 (hostmig rooms only): the parent in `slot` was lost
    /// while its BSS ran and no statue stands for it (refused, before
    /// DataSharing, or a statue whose DataSharing session closed): the
    /// match ends natively.
    ParentLost { room: u32, slot: u8 },
    /// v3.1 NAME-SEAT ([`RelayConfig::seat_map`]): the room's DS aid of
    /// every lobby slot, `aids[slot]` (NO_AID = none). The game draws bomber
    /// aid n in colour n, and the aids follow the order in which the stations
    /// associated, not the lobby slots. The parent's slot is aid 0; a child or
    /// a V22 virtual station has the aid of its association, kept while it is
    /// a K1 statue. Sent when it changes.
    SeatMap { room: u32, aids: [u8; 8] },
    /// 3.7 X-GIRIS (H-125; [`RelayConfig::seat_map`]): the lobby slots associated in the room's open DataSharing session (bit = slot;
    /// a K1 or host statue counts), 0 = no session. Sent when it changes. The lobby tells from it which member the running match
    /// left out (`RoomDetailExt.left_out`).
    DsSlots { room: u32, slots: u8 },
    /// B9 ([`RelayConfig::slow_mark`]): the room's slow-mark level (0 = none,
    /// 1, 2) of every lobby slot, `marks[slot]`. Sent when it changes (all
    /// zero when the DataSharing session ends).
    SlowMark { room: u32, marks: [u8; 8] },
    /// v3.1 B10 ([`RelayConfig::match_summary`]): a DataSharing session of
    /// the room ended; its summary and recommendation (`crate::lcap`), and
    /// the members' whole-session round trips (the live recommendation).
    MatchLcap { room: u32, sum: crate::proto::lobby::MatchLcap, rtt: Vec<crate::lcap::SlotRtt> },
    /// SEY-5 ([`RelayConfig::spectate`]): spectator `spect` of the room
    /// bound ("bound") or its session ended ("gone"); the lobby counts.
    SpectState { room: u32, spect: u8, state: &'static str },
    /// 3.6 A-YERINE-GEC (H-120): the smoothed round trip of spectator `spect`'s session while it drives a seat (a returning or
    /// taking station, REJOIN-1 / BOT-1), every `stats_push_us` like a member's [`RelayEvent::MemberState`]; the lobby shows
    /// it in the newcomer's row (`Taker.rtt_ms`).
    SpectRtt { room: u32, spect: u8, rtt_ms: u32 },
}

pub struct Outgoing {
    pub dst: SocketAddr,
    pub bytes: Vec<u8>,
    pub origin_us: u64,
}

enum RandSource {
    Os,
    Seeded(Rng),
}

impl RandSource {
    fn fill(&mut self, b: &mut [u8]) {
        match self {
            RandSource::Os => crate::util::os_random(b),
            RandSource::Seeded(r) => r.fill(b),
        }
    }
}

struct TicketEntry {
    ticket: Ticket,
    room: u32,
    slot: u8,
    role: u8,
    dev: bool,
    expires_us: u64,
    used: bool,
    live: Option<u64>,
    last_hello_ms: u64,
    retired: VecDeque<u64>,
    /// HELLO token bucket of this ticket (VERIFIED HELLOs): (tokens, last
    /// refill us).
    hello_bucket: (f64, u64),
    /// SEC1-15: the bucket of HELLOs that failed the tag check.
    hello_fail_bucket: (f64, u64),
    /// V3-HOSTMIG F2: a parent ticket whose holder became a host statue: a
    /// HELLO on it gets REJECT ROOM_CLOSED (the old host never rebinds into
    /// the statue's seat).
    retired_statue: bool,
}

struct PathState {
    validated: bool,
    challenge: Option<[u8; 8]>,
    sent_us: u64,
    tries: u32,
    bytes_in: u64,
    bytes_out: u64,
    prev_addr: Option<SocketAddr>,
}

struct SessDs {
    epoch: u32,
    aid: u8,
    k: u64,
    tx: BTreeMap<u64, (u64, u32)>,
    ack_next: u64,
    ack_sack: u32,
    input_ack_dirty: bool,
    /// When the input ack became dirty (it rides along with other traffic
    /// and is forced out after 50 ms).
    input_ack_since: u64,
    last_echo_sent: u64,
    /// Arrival time of the latest DS_ACK from this station.
    last_ack_rx: u64,
    started: bool,
    /// Something changed (new set, ack): scan the window on next flush.
    scan_needed: bool,
    /// Earliest timer-based resend among unacked sets.
    next_scan_us: u64,
    /// M8: a datagram arrived after a gap or while this station waits
    /// (`ds_gap_kick_us`): its oldest unacked set is due on the next scan.
    gap_kick: bool,
    /// M8: when a DS_SET (new, resent or redundant) last went to it.
    last_set_tx_us: u64,
    /// M8: when this station's set ack last advanced (DS open at first).
    ack_moved_us: u64,
}

/// M6 fix: a child's DataSharing state after a graceful close (DS_CLOSE
/// FINAL): the sets up to `final_n` it has not acked are still resent from
/// the closed session's ring (`Room::ds_drain`) until it acks them all or
/// `until` passes, so a set lost just before the close still reaches the
/// child, which consumes every set up to `final_n` before it applies the
/// deauthentication that follows the close.
struct DsDrain {
    sd: SessDs,
    final_n: u64,
    until: u64,
}

/// How long a drain may resend after the close (far beyond L + a few
/// frames, inside the game's ~4-5 s MP lifetime; a child bounds its own
/// hold at L + a few frames anyway).
pub const DS_DRAIN_US: u64 = 2_000_000;

/// An R record waiting for room in the link's R window.
struct Backlogged {
    rec: Record,
    tag: u64,
    sparse: bool,
    origin: u64,
    len: usize,
}

struct Session {
    id: u64,
    addr: SocketAddr,
    link: Link,
    r_backlog: VecDeque<Backlogged>,
    r_backlog_bytes: usize,
    room: u32,
    slot: u8,
    role: u8,
    ticket_id: [u8; 16],
    path: PathState,
    stalled: bool,
    items: Vec<OutItem>,
    violations: u32,
    ds: Option<SessDs>,
    ds_drain: Option<DsDrain>,
    hist: VecDeque<(u64, u32, u32)>,
    /// M5: the history of this slot's previous session(s) in the room (a
    /// runner opens a new relay session at every WM INITIALIZE, e.g. at
    /// the lobby -> match hop), so automatic L sees the whole lobby.
    hist_prev: Vec<VecDeque<(u64, u32, u32)>>,
}

#[derive(Clone)]
struct Assoc {
    slot: u8,
    assoc_epoch: u32,
    /// WM_ROUNDs forwarded to this child / WM_REPLYs accepted from it.
    rounds_out: u64,
    replies_in: u64,
    /// M3b: the newest round number forwarded to it and the round of its
    /// newest accepted reply (replies must be strictly increasing, within
    /// REPLY_WINDOW of the newest round).
    last_round_out: u32,
    last_reply_round: u32,
    /// K1: the child is gone; the relay answers for it (module doc).
    statue: bool,
}

struct PendingAssoc {
    child_slot: u8,
    req: AssocReq,
    assoc_epoch: u32,
    deadline_us: u64,
    forwarded: bool,
}

struct RoomDs {
    epoch: u32,
    seq: Sequencer,
    port: u8,
    data_len: u16,
    aid_bitmap: u16,
    /// the parent's DS_OPEN flags (KIDS_AT_OPEN), copied to every member
    flags: u8,
    ring: VecDeque<(u64, Vec<u8>, u64)>,
    /// U3I-7: composition times of the recent sets (relay clock), the
    /// earliest start of a measurement window (after the DS_OPEN or the
    /// last raise), the last window evaluation and a raise waiting for an
    /// idle point
    comp_t: VecDeque<u64>,
    lr_since: u64,
    lr_last_eval: u64,
    lr_pending: Option<LRaisePending>,
    /// U3I-7: tick-ratio windows, summary and round state (`ladapt`)
    tick: ladapt::DsTick,
    /// SLOWLOG: per-member window accumulators (only with `cfg.evlog`,
    /// `cfg.slow_mark` or `cfg.match_summary`)
    slow: Option<Box<slowlog::DsSlow>>,
    /// B9: the slow-mark levels (only with `cfg.slow_mark`)
    mark: Option<Box<slowmark::MarkTracker>>,
    /// B15: the deadline clocks (empty with late fill off)
    late: latefill::RoomLate,
    /// v3.1 B10: the match summary's accumulator (with `cfg.match_summary`)
    lcap: Option<Box<relay_lcap::DsAcc>>,
    /// SEY-5: the composed sets for the spectator store (watchable rooms
    /// with `cfg.spectate` only)
    spect: Option<Box<spect::Pending>>,
}

struct Room {
    name: String,
    slot_session: [Option<u64>; 8],
    slot_role: [Option<u8>; 8],
    bss_epoch: u32,
    started: bool,
    entry_open: bool,
    max_entry: u8,
    parent_max: u16,
    child_max: u16,
    beacon: Option<(Beacon, Vec<u8>)>,
    assoc: [Option<Assoc>; 8],
    slot_aid: [Option<u8>; 8],
    next_assoc_epoch: u32,
    pending: Vec<PendingAssoc>,
    ds: Option<RoomDs>,
    /// M6 fix: the ring of the last gracefully closed session, kept while
    /// children drain it (DsDrain).
    ds_drain: Option<RoomDs>,
    last_ds_epoch: u32,
    build: Option<([u8; 8], [u8; 20])>,
    /// E12-2 (CILA-SRV): `build` came from the room's PARENT (the host). A room whose pin came from a
    /// child (it connected before the host) is re-pinned by the host's HELLO and the children of
    /// another build get REJECT BUILD_MISMATCH, so the refusal lands on the odd station, not the host.
    build_by_parent: bool,
    /// E12-2: the (build hash, ROM SHA-1) each slot's last accepted HELLO presented.
    slot_build: [Option<([u8; 8], [u8; 20])>; 8],
    cached_l: Option<(u32, u64)>,
    cached_l_why: String,
    /// M5: the background result was computed on >= 59 s of every member's
    /// history (only then is it reused at DS_OPEN; otherwise L is computed
    /// at DS_OPEN on the history there is by then).
    cached_l_full: bool,
    last_job_full: (u64, bool),
    /// M5 fix round: the member list (slot, sid; sid 0 = a slot between
    /// relay sessions, its history parked in `slot_hist`) the background
    /// job ran on; its result is reused at DS_OPEN only for the same list.
    last_job_members: Vec<(u8, u64)>,
    cached_l_members: Vec<(u8, u64)>,
    /// M5: history of the slot's last dropped session (see Session::hist_prev).
    slot_hist: [Vec<VecDeque<(u64, u32, u32)>>; 8],
    last_l_job: u64,
    /// R-1b: the last automatic choice of the M5 rule at a DS_OPEN of this
    /// room (time, L, why), reused for `cfg.l_open_min_us`.
    l_open_last: Option<(u64, u32, String)>,
    /// EQ-1: the member list `l_open_last` was chosen for.
    l_open_members: Vec<(u8, u64)>,
    /// The parent session was replaced or lost and the new one has not
    /// started a BSS yet: ASSOC_REQs (necessarily for the old parent's
    /// epochs) fail at once with NO_PARENT instead of being held.
    awaiting_parent_start: bool,
    /// V3-HOSTMIG F2: host migration is on for this room
    /// ([`Relay::open_room_hostmig`]; always false with the flag off).
    hostmig: bool,
    /// V3-HOSTMIG F2: the host statue standing in this room.
    hs: Option<HostStatueSnap>,
    /// V3-HOSTMIG F2: when the next synthetic round is due.
    hs_next_us: u64,
    /// V3-HOSTMIG F2: the parent's newest real round (round, flags).
    hs_last_round: Option<(u32, u8)>,
    /// v3.1 NAME-SEAT: the last [`RelayEvent::SeatMap`] sent for this room.
    seat_sent: [u8; 8],
    /// 3.7 X-GIRIS: the last [`RelayEvent::DsSlots`] sent for this room.
    ds_slots_sent: u8,
    /// B9: the last [`RelayEvent::SlowMark`] sent for this room.
    mark_sent: [u8; 8],
    /// v3.1 LCAP: the room's own ceiling ([`Relay::set_room_l_max`]; None =
    /// the relay's policy)
    l_max: Option<u32>,
}

impl Room {
    /// v3.1 NAME-SEAT: the DS aid of each lobby slot (NO_AID = none): aid 0
    /// for the parent's slot, the association's aid for every child and V22
    /// virtual station, also while it stands as a K1 statue (a live
    /// association of the same slot wins over its statue).
    fn seat_map(&self) -> [u8; 8] {
        let mut m = [NO_AID; 8];
        for s in 0..8 {
            if self.slot_role[s] == Some(role::PARENT) {
                m[s] = 0;
            }
        }
        for live in [false, true] {
            for (aid, a) in self.assoc.iter().enumerate() {
                if let Some(a) = a {
                    if a.statue != live && (a.slot as usize) < 8 && aid > 0 && aid < 8 {
                        m[a.slot as usize] = aid as u8;
                    }
                }
            }
        }
        m
    }
    fn parent_sid(&self) -> Option<u64> {
        for s in 0..8 {
            if self.slot_role[s] == Some(role::PARENT) {
                return self.slot_session[s];
            }
        }
        None
    }
    fn sessions(&self) -> Vec<u64> {
        self.slot_session.iter().flatten().copied().collect()
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum DropWhy {
    Timeout,
    Left,
    Replaced,
    Violation,
    QueueCap,
    RoomClosed,
    /// E12-2: the host's HELLO pinned another build than this child's; the child is sent REJECT 4.
    BuildMismatch,
}

impl DropWhy {
    /// Event log name.
    fn name(self) -> &'static str {
        match self {
            DropWhy::Timeout => "timeout",
            DropWhy::Left => "left",
            DropWhy::Replaced => "replaced",
            DropWhy::Violation => "violation",
            DropWhy::QueueCap => "queue_cap",
            DropWhy::RoomClosed => "room_closed",
            DropWhy::BuildMismatch => "build_mismatch",
        }
    }
}

/// Event log name of a DISASSOC origin (K1 statue records).
fn origin_name(origin: u8) -> &'static str {
    match origin {
        disassoc_origin::PARENT => "parent",
        disassoc_origin::CHILD => "child",
        disassoc_origin::RELAY_TIMEOUT => "relay_timeout",
        disassoc_origin::RELAY_RESET => "relay_reset",
        _ => "other",
    }
}

pub fn is_private(ip: IpAddr) -> bool {
    match ip {
        IpAddr::V4(v) => v.is_loopback() || v.is_private() || v.is_link_local(),
        IpAddr::V6(v) => {
            v.is_loopback() || (v.segments()[0] & 0xfe00) == 0xfc00 || (v.segments()[0] & 0xffc0) == 0xfe80
        }
    }
}

pub struct Relay {
    pub cfg: RelayConfig,
    sessions: HashMap<u64, Session>,
    tickets: HashMap<[u8; 16], TicketEntry>,
    rooms: HashMap<u32, Room>,
    out: Vec<Outgoing>,
    pub counters: RelayCounters,
    pub latency: Hist,
    /// IO-shell measurement: receive -> end of relay processing (before
    /// the first send syscall), us.
    pub proc_latency: Hist,
    /// Same two histograms for the current stats interval (reset by the
    /// IO shell after each `--stats-log` line).
    pub latency_iv: Hist,
    pub proc_latency_iv: Hist,
    rand: RandSource,
    hello_ip_limit: crate::util::RateTable,
    events: Vec<RelayEvent>,
    next_room_id: u32,
    last_beacon_push: u64,
    last_stats_push: u64,
    /// Echo send time of the datagram whose records are being processed.
    cur_echo_sent: Option<u64>,
    /// M8 close-out ruling 2: whole-session RTT history per lobby room name.
    sess_hist: HashMap<String, RoomSessHist>,
    /// Opt-in RTT trace records (`cfg.rtt_trace`), drained by the IO shell.
    pub rtt_trace: Vec<RttTraceRec>,
    pub rtt_trace_dropped: u64,
    /// Event log records and tallies (`cfg.evlog`), drained by the IO shell.
    pub evlog: crate::evlog::RelayLog,
    /// V22: virtual stations per room (`cfg.party`).
    party: vstation::RelayParty,
    /// R-1c: background L jobs handed out by `take_l_jobs` and not yet
    /// answered (`set_l_result_why`): room -> rows of the job's input.
    l_jobs_out: BTreeMap<u32, usize>,
    /// R-1d: upper bound of all automatic-L history bytes (adds growth;
    /// recounted by `hist_may_grow`) and when it was last recounted.
    hist_bytes_ub: usize,
    hist_recount_us: Option<u64>,
    /// R-1d: upper bound of all R-lane bytes (adds what is queued or
    /// buffered; recounted by `r_held_check` at every poll).
    r_held_ub: usize,
    /// SEY-5: spectator tickets, sessions and store (`spect`).
    spect: spect::RelaySpect,
}

impl Relay {
    pub fn new(cfg: RelayConfig) -> Self {
        Self::build(cfg, RandSource::Os)
    }

    /// Deterministic randomness (simulation, fuzzing).
    pub fn new_seeded(cfg: RelayConfig, seed: u64) -> Self {
        Self::build(cfg, RandSource::Seeded(Rng::new(seed)))
    }

    fn build(cfg: RelayConfig, rand: RandSource) -> Self {
        let hello_ip_limit = crate::util::RateTable::new(HELLO_IP_SLOTS, cfg.hello_burst, cfg.hello_per_s);
        let spect = spect::RelaySpect::new(&cfg);
        Relay {
            cfg,
            sessions: HashMap::new(),
            tickets: HashMap::new(),
            rooms: HashMap::new(),
            out: Vec::new(),
            counters: RelayCounters::default(),
            latency: Hist::new(),
            proc_latency: Hist::new(),
            latency_iv: Hist::new(),
            proc_latency_iv: Hist::new(),
            rand,
            hello_ip_limit,
            events: Vec::new(),
            next_room_id: 1,
            last_beacon_push: 0,
            last_stats_push: 0,
            cur_echo_sent: None,
            sess_hist: HashMap::new(),
            rtt_trace: Vec::new(),
            rtt_trace_dropped: 0,
            evlog: crate::evlog::RelayLog::default(),
            party: vstation::RelayParty::default(),
            l_jobs_out: BTreeMap::new(),
            hist_bytes_ub: 0,
            hist_recount_us: None,
            r_held_ub: 0,
            spect,
        }
    }

    /// The session history of a lobby room name (tests, diagnostics).
    pub fn session_history(&self, name: &str) -> Option<&RoomSessHist> {
        self.sess_hist.get(name)
    }

    /// Record one RTT sample into the session history of `room_id`'s lobby
    /// room name and, when enabled, into the RTT trace.
    fn note_sess_rtt(&mut self, now: u64, room_id: u32, slot: u8, seq: u32, rtt_us: u32, in_ds: bool) {
        if self.cfg.rtt_trace {
            if self.rtt_trace.len() < RTT_TRACE_BUF_MAX {
                self.rtt_trace.push(RttTraceRec {
                    t_us: now,
                    room: room_id,
                    slot,
                    seq,
                    rtt_us,
                    in_ds,
                });
            } else {
                self.rtt_trace_dropped += 1;
            }
        }
        if (slot as usize) >= 8 || rtt_us == 0 {
            return;
        }
        let Some(name) = self.rooms.get(&room_id).map(|r| r.name.as_str()) else {
            return;
        };
        if !self.sess_hist.contains_key(name) {
            self.sess_hist.retain(|_, h| now.saturating_sub(h.last_us) <= SESS_TTL_US);
            while self.sess_hist.len() >= SESS_ROOMS_MAX {
                let oldest = self.sess_hist.iter().min_by_key(|(_, h)| h.last_us).map(|(k, _)| k.clone());
                match oldest {
                    Some(k) => {
                        self.sess_hist.remove(&k);
                    }
                    None => break,
                }
            }
            self.sess_hist.insert(name.to_string(), RoomSessHist::default());
        }
        let h = self.sess_hist.get_mut(name).unwrap();
        h.last_us = now;
        h.slots[slot as usize].get_or_insert_with(SlotSessHist::new).add(now, rtt_us, in_ds);
    }

    /// The session rule for a relay room and member slots (tests,
    /// diagnostics); `None` without session history.
    pub fn session_rule_for(&self, now: u64, room_id: u32, slots: &[u8]) -> Option<(u32, String)> {
        let (min, max) = match self.l_policy_for(room_id) {
            LPolicy::Auto { min, max, .. } => (min, max),
            LPolicy::Fixed(_) => (dsseq::L_MIN, dsseq::L_MAX),
        };
        let members: Vec<(u8, u64)> = slots.iter().map(|s| (*s, 0)).collect();
        self.session_rule(now, room_id, &members, min, max)
    }

    /// The room's session history and the members' slot histories that the
    /// session rule counts (>= 2 s); `None` without a usable session history
    /// of the room.
    fn sess_members(&self, now: u64, room_id: u32, members: &[(u8, u64)]) -> Option<(&RoomSessHist, Vec<(u8, &SlotSessHist)>)> {
        let name = self.rooms.get(&room_id)?.name.as_str();
        let h = self.sess_hist.get(name)?;
        if now.saturating_sub(h.last_us) > SESS_TTL_US {
            return None;
        }
        let v = members
            .iter()
            .filter_map(|(slot, _)| h.slots.get(*slot as usize).and_then(|s| s.as_ref()).map(|sh| (*slot, sh)))
            .filter(|(_, sh)| sh.total_us >= 2_000_000)
            .collect();
        Some((h, v))
    }

    /// L9: the session rule's history of `members` is short (its margin is
    /// above 1: [`crate::lcap::margin_k`]) or missing, so an isolated spike
    /// is left out (`RelayConfig::l_spike_filter`).
    fn sess_short(&self, now: u64, room_id: u32, members: &[(u8, u64)]) -> bool {
        match self.sess_members(now, room_id, members) {
            Some((_, v)) if !v.is_empty() => {
                let shortest = v.iter().map(|(_, sh)| sh.total_us as f64 / 1e6).fold(f64::INFINITY, f64::min);
                let room_match = v.iter().map(|(_, sh)| sh.match_us as f64 / 1e6).fold(0.0, f64::max);
                crate::lcap::margin_k(shortest, room_match) > 1.0
            }
            _ => true,
        }
    }

    /// N-GECIKME: every member's lobby history is there and steady
    /// (`RelayConfig::l_first_steady_ms`; only with late fill, whose deadline
    /// catches what a short history missed).
    fn first_steady(&self, now: u64, room_id: u32, members: &[(u8, u64)]) -> bool {
        self.cfg.late_fill
            && self.sess_members(now, room_id, members).map_or(false, |(_, v)| {
                !v.is_empty()
                    && v.len() == members.len()
                    && v.iter().all(|(_, sh)| sh.quantile_ms(SESS_Q) - sh.quantile_ms(0.5) < self.cfg.l_first_steady_ms)
            })
    }

    /// The session rule ([`session_l`]) for the room's L members. L9: while
    /// the history is short ([`Relay::sess_short`]) a member's isolated spike
    /// is left out of its p99.5 ([`SlotSessHist::spike_tail_ms`]).
    fn session_rule(&self, now: u64, room_id: u32, members: &[(u8, u64)], min: u32, max: u32) -> Option<(u32, String)> {
        self.session_rule_n(now, room_id, members, min, max).map(|(l, why, _)| (l, why))
    }

    /// [`Relay::session_rule`] and L9's note of the members whose spike was
    /// left out ("slotN p99.5 A -> B ms, ..."; empty when none).
    fn session_rule_n(&self, now: u64, room_id: u32, members: &[(u8, u64)], min: u32, max: u32) -> Option<(u32, String, String)> {
        let spike = self.cfg.l_spike_filter && self.sess_short(now, room_id, members);
        let (h, v) = self.sess_members(now, room_id, members)?;
        let mut ms = Vec::new();
        let mut left_out = Vec::new();
        for (slot, sh) in v {
            let q = sh.quantile_ms(SESS_Q);
            let q_ms = if spike { sh.spike_tail_ms(SESS_Q) } else { q };
            if q_ms < q {
                left_out.push(format!("slot{} p99.5 {:.0} -> {:.0} ms", slot, q, q_ms));
            }
            ms.push(SessMember {
                slot,
                p50_ms: sh.quantile_ms(0.5),
                q_ms,
                total_s: sh.total_us as f64 / 1e6,
                match_s: sh.match_us as f64 / 1e6,
            });
        }
        session_l(&ms, min, max).map(|(l, why)| (l, format!("match {} of this lobby room: {}", h.ds_opens + 1, why), left_out.join(", ")))
    }

    // ---------------------------------------------------------- rooms API

    /// Register a room and its tickets. `members`: (ticket, slot, role).
    /// Tickets must be used within `ttl_us`; dev tickets are accepted only
    /// from loopback/private addresses. V3-HOSTMIG: host migration follows
    /// `RelayConfig::host_statue` (dev rooms, tests); the lobby uses
    /// [`Relay::open_room_hostmig`].
    pub fn open_room(
        &mut self,
        now: u64,
        name: &str,
        members: &[(Ticket, u8, u8)],
        ttl_us: u64,
        dev: bool,
    ) -> u32 {
        let hm = self.cfg.host_statue;
        self.open_room_hostmig(now, name, members, ttl_us, dev, hm)
    }

    /// [`Relay::open_room`] with host migration for this room only when
    /// `hostmig` (plan finding 2: the creator's caps) and the relay's
    /// `host_statue` flag are both on.
    pub fn open_room_hostmig(
        &mut self,
        now: u64,
        name: &str,
        members: &[(Ticket, u8, u8)],
        ttl_us: u64,
        dev: bool,
        hostmig: bool,
    ) -> u32 {
        let id = self.next_room_id;
        self.next_room_id += 1;
        let mut room = Room {
            name: name.to_string(),
            slot_session: [None; 8],
            slot_role: [None; 8],
            bss_epoch: 0,
            started: false,
            entry_open: false,
            max_entry: 0,
            parent_max: 0,
            child_max: 0,
            beacon: None,
            assoc: Default::default(),
            slot_aid: [None; 8],
            next_assoc_epoch: 1,
            pending: Vec::new(),
            ds: None,
            ds_drain: None,
            last_ds_epoch: 0,
            build: None,
            build_by_parent: false,
            slot_build: [None; 8],
            cached_l: None,
            cached_l_why: String::new(),
            cached_l_full: false,
            last_job_full: (0, false),
            last_job_members: Vec::new(),
            cached_l_members: Vec::new(),
            slot_hist: Default::default(),
            last_l_job: 0,
            l_open_last: None,
            l_open_members: Vec::new(),
            awaiting_parent_start: false,
            hostmig: hostmig && self.cfg.host_statue,
            hs: None,
            hs_next_us: 0,
            hs_last_round: None,
            seat_sent: [NO_AID; 8],
            ds_slots_sent: 0,
            mark_sent: [0; 8],
            l_max: None,
        };
        for (t, slot, r) in members {
            if *slot > MAX_SLOT {
                continue;
            }
            room.slot_role[*slot as usize] = Some(*r);
            self.tickets.insert(
                t.id,
                TicketEntry {
                    ticket: t.clone(),
                    room: id,
                    slot: *slot,
                    role: *r,
                    dev,
                    expires_us: now.saturating_add(ttl_us),
                    used: false,
                    live: None,
                    last_hello_ms: 0,
                    retired: VecDeque::new(),
                    hello_bucket: (0.0, 0),
                    hello_fail_bucket: (0.0, 0),
                    retired_statue: false,
                },
            );
        }
        self.rooms.insert(id, room);
        id
    }

    pub fn close_room(&mut self, now: u64, id: u32) {
        self.spect_close_room(now, id);
        let sids: Vec<u64> = self.rooms.get(&id).map(|r| r.sessions()).unwrap_or_default();
        for sid in sids {
            self.drop_session(now, sid, DropWhy::RoomClosed);
        }
        if self.cfg.evlog {
            // members that left normally report their RTT with the room
            for slot in self.evlog.rtt_due_slots(id) {
                self.evlog.rtt_take(id, slot);
                self.ev_rtt(now, id, slot);
            }
            self.evlog.forget_room(id);
        }
        self.tickets.retain(|_, t| t.room != id);
        self.rooms.remove(&id);
        self.party_close_room(id);
    }

    pub fn room_name(&self, id: u32) -> Option<&str> {
        self.rooms.get(&id).map(|r| r.name.as_str())
    }

    pub fn session_count(&self) -> usize {
        self.sessions.len()
    }

    pub fn take_out(&mut self) -> Vec<Outgoing> {
        std::mem::take(&mut self.out)
    }

    pub fn take_events(&mut self) -> Vec<RelayEvent> {
        std::mem::take(&mut self.events)
    }

    /// Called by the IO layer after a datagram with `origin_us` was sent.
    pub fn record_latency(&mut self, us: u64) {
        self.latency.add(us);
        self.latency_iv.add(us);
    }

    pub fn record_processing(&mut self, us: u64) {
        self.proc_latency.add(us);
        self.proc_latency_iv.add(us);
    }

    pub fn next_wakeup(&self, now: u64) -> u64 {
        if self.sessions.is_empty() {
            now + 50_000
        } else {
            now + self.cfg.tick_us
        }
    }

    pub fn snapshot(&self) -> RelaySnapshot {
        let mut per: Vec<SessionSnap> = self
            .sessions
            .values()
            .map(|s| SessionSnap {
                session_id: format!("{:016x}", s.id),
                room: s.room,
                slot: s.slot,
                role: s.role,
                addr: s.addr.to_string(),
                validated: s.path.validated,
                srtt_us: s.link.rtt.srtt_us(),
                rttvar_us: s.link.rtt.rttvar_us(),
                min_rtt_us: s.link.rtt.min_us(),
                rx_loss_ppm: s.link.stats.rx_loss_ppm(),
                link: s.link.stats.clone(),
                r_backlog: s.r_backlog.len(),
            })
            .collect();
        per.sort_by_key(|s| (s.room, s.slot));
        let mut rooms: Vec<RoomSnap> = self
            .rooms
            .iter()
            .map(|(id, r)| RoomSnap {
                room: *id,
                name: r.name.clone(),
                sessions: r.sessions().len(),
                bss_epoch: r.bss_epoch,
                associated: r.assoc.iter().flatten().count(),
                ds_epoch: r.ds.as_ref().map(|d| d.epoch),
                ds_l: r.ds.as_ref().map(|d| d.seq.l),
                ds_newest: r.ds.as_ref().and_then(|d| d.seq.newest()),
                ds_halted: r.ds.as_ref().map_or(false, |d| d.seq.is_halted()),
                ds_asserts: r.ds.as_ref().map(|d| d.seq.asserts.clone()),
                ds_stats: r.ds.as_ref().map(|d| d.seq.stats.clone()),
                k1_statues: (1..=MAX_AID)
                    .filter(|a| r.assoc[*a as usize].as_ref().map_or(false, |x| x.statue))
                    .fold(0u16, |b, a| b | (1 << a)),
                k1_statue_slots: r.assoc.iter().flatten().filter(|x| x.statue).map(|x| x.slot).collect(),
                party: self.party_snap(*id),
                hostmig: r.hostmig,
                host_statue: r.hs.clone(),
            })
            .collect();
        rooms.sort_by_key(|r| r.room);
        RelaySnapshot {
            counters: self.counters.clone(),
            added_latency_us: self.latency.summary(),
            processing_us: self.proc_latency.summary(),
            sessions: self.sessions.len(),
            rooms: self.rooms.len(),
            per_session: per,
            per_room: rooms,
            spect: self.spect.counters.clone(),
        }
    }

    /// M6 fix (tests): the newest set of the room's open or drained
    /// (gracefully closed) DataSharing session.
    pub fn ds_state_any(&self, room: u32) -> Option<u64> {
        let r = self.rooms.get(&room)?;
        r.ds.as_ref().or(r.ds_drain.as_ref())?.seq.newest()
    }

    /// Sequencer view for tests/probes: (newest set, asserts) of a room.
    pub fn ds_state(&self, room: u32) -> Option<(Option<u64>, dsseq::SeqAsserts, u32)> {
        let r = self.rooms.get(&room)?;
        let d = r.ds.as_ref()?;
        Some((d.seq.newest(), d.seq.asserts.clone(), d.seq.l))
    }

    fn log(&self, msg: impl FnOnce() -> String) {
        if self.cfg.log {
            eprintln!("[relay] {}", msg());
        }
    }

    // ---------------------------------------------------------- event log

    /// Push one event log record of relay room `rr` (callers check
    /// `cfg.evlog` first, so nothing is built while the log is off).
    fn ev(&mut self, now: u64, rr: u32, kind: &'static str, f: Vec<(&'static str, serde_json::Value)>) {
        let room = self.rooms.get(&rr).map(|r| r.name.clone());
        self.evlog.push(crate::evlog::Ev::new(now, room, Some(rr), kind, f));
    }

    /// `rtt`: the member's time-weighted RTT over its lobby room's session
    /// (in-game lobby plus every match, `SlotSessHist`) and its stalls in
    /// this match.
    fn ev_rtt(&mut self, now: u64, rr: u32, slot: u8) {
        let h = self
            .rooms
            .get(&rr)
            .and_then(|r| self.sess_hist.get(&r.name))
            .and_then(|h| h.slots.get(slot as usize).cloned().flatten());
        let (stalls, stall_max) = self.evlog.stall_info(rr, slot);
        // quantiles are null without a time-weighted history
        let q = |p: f64| h.as_ref().filter(|h| h.total_us > 0).map(|h| h.quantile_ms(p));
        let mut f: Vec<(&'static str, serde_json::Value)> = vec![("slot", slot.into())];
        f.push(("p50", q(0.5).into()));
        f.push(("p95", q(0.95).into()));
        f.push(("p99", q(0.99).into()));
        f.push(("max", q(1.0).into()));
        f.push(("samples", h.as_ref().map_or(0, |h| h.samples).into()));
        f.push(("match_s", h.as_ref().map_or(0.0, |h| (h.match_us / 100_000) as f64 / 10.0).into()));
        f.push(("stalls", stalls.into()));
        f.push(("stall_max_ms", stall_max.into()));
        self.ev(now, rr, "rtt", f);
    }

    fn ev_hello_reject(&mut self, now: u64, rr: u32, slot: u8, why: &'static str) {
        if self.cfg.evlog {
            self.ev(now, rr, "hello_reject", vec![("slot", slot.into()), ("why", why.into())]);
        }
    }

    // ---------------------------------------------------------- receive

    pub fn on_datagram(&mut self, now: u64, src: SocketAddr, data: &[u8]) {
        self.on_datagram_inner(now, src, data);
        // R-1d: the R lanes' global bound, once the datagram is fully
        // handled (a session is not disconnected in the middle of one)
        if self.r_held_ub > self.cfg.r_held_max {
            self.r_held_check(now);
        }
    }

    fn on_datagram_inner(&mut self, now: u64, src: SocketAddr, data: &[u8]) {
        self.counters.rx_dgrams += 1;
        self.counters.rx_bytes += data.len() as u64;
        // v3 (V3-PUB): an oversized datagram is dropped before any parsing
        // (counted on its own and, as before, as malformed)
        if data.len() > MAX_DATAGRAM {
            self.counters.oversized += 1;
            self.counters.malformed += 1;
            return;
        }
        let h = match Header::decode(data) {
            Ok(h) => h,
            Err(_) => {
                self.counters.malformed += 1;
                return;
            }
        };
        if h.kind == KIND_HELLO {
            self.on_hello(now, src, &h, data);
            return;
        }
        let sid = h.session_id;
        // SEY-5: a spectator session (never in `sessions`)
        if self.cfg.spectate && self.spect_has(sid) {
            self.spect_datagram(now, src, &h, data);
            return;
        }
        let (info, prev_rx_us) = {
            let Some(s) = self.sessions.get_mut(&sid) else {
                self.counters.unknown_session += 1;
                return;
            };
            if !s.link.precheck(h.seq) {
                s.link.stats.replayed += 1;
                self.counters.replayed += 1;
                return;
            }
            let prev_rx_us = s.link.last_rx_us;
            match s.link.receive(now, &h, data) {
                Ok(i) => (i, prev_rx_us),
                Err(RecvError::BadTag) => {
                    self.counters.bad_tag += 1;
                    return;
                }
                Err(RecvError::Replay) => {
                    self.counters.replayed += 1;
                    return;
                }
            }
        };
        // address handling (NAT rebinding / roaming)
        self.note_source(sid, src, info.newest, data.len());
        // M8 close-out ruling 2: the lobby room's whole-session RTT history
        // (and the opt-in RTT trace), one sample per new datagram
        {
            let s = &self.sessions[&sid];
            if s.hist.back().map_or(true, |x| x.1 < h.seq) {
                let (room_id, slot, in_ds) = (s.room, s.slot, s.ds.is_some());
                let rtt_now = s.link.rtt.latest_us() as u32;
                self.note_sess_rtt(now, room_id, slot, h.seq, rtt_now, in_ds);
                if in_ds && self.cfg.evlog {
                    self.slow_rtt(now, sid, rtt_now);
                }
            }
        }
        self.hist_push(now, sid, h.seq);
        {
            let s = self.sessions.get_mut(&sid).unwrap();
            // M8: the first datagram after a silence of the station's
            // uplink (the downlink may have been silent too), or any
            // datagram of a station that still misses sets while nothing
            // carries one to it: its unacked sets go out again now (the
            // oldest as due, the rest as fill), not one RTO/echo later
            let gap = self.cfg.ds_gap_kick_us;
            if let Some(sd) = s.ds.as_mut().filter(|_| gap > 0) {
                if prev_rx_us > 0 && now.saturating_sub(prev_rx_us) >= gap {
                    sd.gap_kick = true;
                    sd.scan_needed = true;
                    self.counters.ds_gap_kicks += 1;
                }
            }
            if s.stalled {
                s.stalled = false;
                let (room, slot) = (s.room, s.slot);
                self.member_event(now, room, slot, member_event::RESUMED, 0, 0);
                if self.cfg.evlog {
                    let ms = (now.saturating_sub(prev_rx_us) / 1000).min(u32::MAX as u64) as u32;
                    self.evlog.resumed(room, slot, ms);
                }
            }
        }
        // V22: with the party flag off a PARTY_INPUT is an unknown record,
        // exactly as before V22 (the whole datagram is dropped)
        let parsed = parse_records(payload_of(&info.plain))
            .and_then(|f| if self.cfg.party { Ok(f) } else { crate::vstation::reject_party_off(f) });
        let frames = match parsed {
            Ok(f) => f,
            Err(_) => {
                self.counters.record_errors += 1;
                self.violation(now, sid, "malformed records");
                return;
            }
        };
        self.cur_echo_sent = info.echo_sent_us;
        for f in frames {
            if !self.sessions.contains_key(&sid) {
                return;
            }
            match f.rseq {
                Some(rs) => {
                    let recs = {
                        let link = &mut self.sessions.get_mut(&sid).unwrap().link;
                        let held = link.r_in_buffered();
                        let recs = link.recv_r(now, rs, f.rec);
                        // R-1d: a record now waiting for an earlier one
                        self.r_held_ub += link.r_in_buffered().saturating_sub(held) * R_IN_REC_BYTES;
                        recs
                    };
                    for r in recs {
                        if !self.sessions.contains_key(&sid) {
                            return;
                        }
                        self.handle_r(now, sid, r);
                    }
                }
                None => self.handle_unreliable(now, sid, f.rec),
            }
        }
        // M8 arrival rule (after this datagram's DS_ACK was applied): the
        // station is alive, its set ack has not moved for two frames while
        // sets are unacked (it waits for a set: downlink silence), and
        // nothing carried a set to it for about a frame: its window goes out
        // again now, about once per frame. Requiring the stuck ack keeps the
        // rule silent on a clean link, where an extra datagram would only
        // queue ahead of the next set.
        let fr = self.cfg.link.frame_us;
        if self.cfg.set_fill && self.cfg.ds_gap_kick_us > 0 {
            if let Some(sd) = self.sessions.get_mut(&sid).and_then(|s| s.ds.as_mut()) {
                if !sd.gap_kick
                    && !sd.tx.is_empty()
                    && now >= sd.ack_moved_us + 2 * fr
                    && now >= sd.last_set_tx_us + self.cfg.ds_kick_after_us
                {
                    sd.gap_kick = true;
                    sd.scan_needed = true;
                    self.counters.ds_arrival_kicks += 1;
                }
            }
        }
    }

    /// The authenticated datagram (or HELLO) with `newest` seq of session
    /// `sid` came from `src`: path migration / revert and the
    /// anti-amplification byte count of an unvalidated path.
    fn note_source(&mut self, sid: u64, src: SocketAddr, newest: bool, len: usize) {
        let Some(s) = self.sessions.get_mut(&sid) else {
            return;
        };
        if src != s.addr {
            if newest && !s.path.validated && s.path.prev_addr == Some(src) {
                // the previous, validated path is alive and newer: undo a
                // migration that was not validated (an on-path attacker
                // re-sending a lost datagram cannot hold the session for
                // more than one datagram)
                s.addr = src;
                s.path.validated = true;
                s.path.challenge = None;
                s.path.prev_addr = None;
                self.counters.path_reverted += 1;
            } else if newest {
                let old = s.addr;
                s.path.prev_addr = if s.path.validated { Some(old) } else { s.path.prev_addr };
                s.addr = src;
                s.path.validated = false;
                s.path.bytes_in = 0;
                s.path.bytes_out = 0;
                s.path.challenge = None;
                s.path.tries = 0;
                s.path.sent_us = 0;
                self.counters.path_migrations += 1;
            }
        }
        if !s.path.validated && src == s.addr {
            s.path.bytes_in += len as u64;
        }
    }

    /// HELLO rate limits (after the ticket lookup), before the tag check: a
    /// fixed-size per-IP table (O(1), bounded memory whatever the number of
    /// spoofed sources) and, per ticket, the budget of HELLOs that FAILED the
    /// tag check (SEC1-15), which bounds key derivations and tag checks.
    /// SEC5-REV-3: the budget is checked for every source, the ticket
    /// holder's last verified address included (a spoofer using that address
    /// would otherwise get unbounded tag checks); failed tags from any source
    /// are charged to it, so the holder is only ever refused after 20 forged
    /// HELLOs in a burst (then 10 per second refill). A HELLO that verifies
    /// is charged to `hello_bucket` only after the tag verified
    /// ([`Relay::hello_verified_ok`]).
    fn hello_rate_ok(&mut self, now: u64, ip: IpAddr, ticket_id: &[u8; 16]) -> bool {
        // v3 round 2 (F6): keyed on the source, an IPv6 address's /64;
        // v3 server30: skipped with `--abuse off` (cfg.hello_per_ip false)
        if self.cfg.hello_per_ip && !self.hello_ip_limit.allow(now, crate::util::limit_key(ip)) {
            return false;
        }
        let (burst, rate) = (self.cfg.hello_fail_burst, self.cfg.hello_fail_per_s);
        let Some(t) = self.tickets.get(ticket_id) else {
            return false;
        };
        // peek: a copy of the bucket, so a HELLO that verifies costs nothing
        let mut peek = t.hello_fail_bucket;
        if !crate::util::bucket_take(&mut peek, now, burst, rate) {
            self.counters.hello_ticket_limited += 1;
            return false;
        }
        true
    }

    /// SEC1-15: a HELLO's tag failed: charge the ticket's failed-tag budget.
    fn hello_failed_tag(&mut self, now: u64, ticket_id: &[u8; 16]) {
        let (burst, rate) = (self.cfg.hello_fail_burst, self.cfg.hello_fail_per_s);
        if let Some(t) = self.tickets.get_mut(ticket_id) {
            crate::util::bucket_take(&mut t.hello_fail_bucket, now, burst, rate);
        }
    }

    /// SEC1-15: a HELLO's tag verified: charge the ticket's verified-HELLO
    /// bucket (`hello_burst` / `hello_per_s`).
    fn hello_verified_ok(&mut self, now: u64, ticket_id: &[u8; 16]) -> bool {
        let (burst, rate) = (self.cfg.hello_burst, self.cfg.hello_per_s);
        let Some(t) = self.tickets.get_mut(ticket_id) else {
            return false;
        };
        if !crate::util::bucket_take(&mut t.hello_bucket, now, burst, rate) {
            self.counters.hello_ticket_limited += 1;
            return false;
        }
        true
    }

    /// Size of the per-IP HELLO limiter table (constant; tests).
    pub fn hello_limiter_slots(&self) -> usize {
        self.hello_ip_limit.slots()
    }

    fn send_reject(&mut self, now: u64, src: SocketAddr, t: &Ticket, sid: u64, reason: u8) {
        let keys = t.session_keys(sid);
        let mut l = Link::new(self.cfg.link.clone(), sid, keys.s2c, keys.c2s);
        // SEC-3: a REJECT has no session; its seq is random in the upper half, so two REJECTs to resent HELLOs
        // (and the session a later HELLO may open, seq 1, 2, ...) never share a nonce under this s2c key
        let mut r = [0u8; 4];
        self.rand.fill(&mut r);
        l.set_next_seq(0x8000_0000 | (u32::from_le_bytes(r) & 0x7FFF_FFFE));
        let item = OutItem {
            bytes: encode_framed(None, &Record::Reject(Reject { reason })),
            prio: prio::CONTROL,
            key: 0,
            origin_us: 0,
        };
        for d in l.build(now, vec![item], false, None).datagrams {
            self.out.push(Outgoing {
                dst: src,
                bytes: d.bytes,
                origin_us: 0,
            });
        }
        self.counters.hello_rejected += 1;
    }

    fn on_hello(&mut self, now: u64, src: SocketAddr, h: &Header, data: &[u8]) {
        self.counters.hello_rx += 1;
        // SEC-3 (B2W/3): proto, flags and ticket_id are the HELLO's clear part; the rest (MAC, build, ROM hash,
        // clock) is read only after the tag verified
        let (Some(flags), Some(tid)) = (hello_flags(data), hello_ticket_id(data)) else {
            self.counters.malformed += 1;
            return;
        };
        if flags != 0 {
            // SEY-5: a spectator HELLO (flags SPECTATOR)
            if self.cfg.spectate && self.spect_hello(now, src, h, data) {
                return;
            }
            self.counters.malformed += 1;
            return;
        }
        // Unknown ticket: one hash lookup, no state kept (cheapest check
        // first; an off-path flood from spoofed sources ends here).
        if !self.tickets.contains_key(&tid) {
            if self.cfg.spectate && self.spect_flagless(&tid) {
                return;
            }
            self.counters.hello_unknown_ticket += 1;
            return;
        }
        if !self.hello_rate_ok(now, src.ip(), &tid) {
            self.counters.hello_rate_limited += 1;
            return;
        }
        let sid = h.session_id;
        let (ticket, room_id, slot, role_, live, dev) = match self.tickets.get(&tid) {
            Some(t) => (t.ticket.clone(), t.room, t.slot, t.role, t.live, t.dev),
            None => return,
        };
        if dev && !is_private(src.ip()) {
            self.counters.hello_dev_nonprivate += 1;
            return;
        }
        let keys = ticket.session_keys(sid);
        let Some(plain) = keys.c2s.open_datagram(data) else {
            self.counters.hello_bad_tag += 1;
            self.hello_failed_tag(now, &tid);
            return;
        };
        let hello = match Hello::decode(payload_of(&plain)) {
            Ok(x) => x,
            Err(_) => {
                self.counters.malformed += 1;
                return;
            }
        };
        // SEC1-15: authenticated: the verified-HELLO bucket (hello_ticket_limited counts its refusals too)
        if !self.hello_verified_ok(now, &hello.ticket_id) {
            self.counters.hello_rate_limited += 1;
            return;
        }
        // V3-HOSTMIG F2: the old host of a host statue never rebinds into
        // the statue's seat (authenticated HELLOs only, rate-limited above)
        if self.tickets.get(&hello.ticket_id).map_or(false, |t| t.retired_statue) {
            self.counters.hostmig.hello_retired += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::ROOM_CLOSED);
            self.ev_hello_reject(now, room_id, slot, "host_statue");
            return;
        }
        // HELLO retransmission for the live session (a fresh seq; from a
        // new address it migrates the session like any newest datagram,
        // e.g. when the client's NAT mapping changed before WELCOME)
        if live == Some(sid) {
            let Some(s) = self.sessions.get_mut(&sid) else {
                return;
            };
            let fresh = if s.link.precheck(h.seq) {
                s.link.receive(now, h, data).ok()
            } else {
                None
            };
            let accepted = match fresh {
                Some(info) if src == s.addr || info.newest => {
                    self.note_source(sid, src, info.newest, data.len());
                    true
                }
                _ => false,
            };
            if accepted {
                self.counters.hello_retransmit += 1;
                let w = self.welcome_record(role_, slot);
                let Some(s) = self.sessions.get_mut(&sid) else {
                    return;
                };
                s.items.push(OutItem {
                    bytes: encode_framed(None, &w),
                    prio: prio::CONTROL,
                    key: 0,
                    origin_us: 0,
                });
            } else {
                self.counters.hello_replay += 1;
            }
            return;
        }
        {
            let t = self.tickets.get(&hello.ticket_id).unwrap();
            if t.retired.contains(&sid) {
                self.counters.hello_replay += 1;
                return;
            }
            if hello.client_time_ms <= t.last_hello_ms {
                self.counters.hello_stale += 1;
                return;
            }
            // SEC1-12: a time far ahead of the relay's clock (authenticated, so the
            // refusal is answered; counted with the stale HELLOs)
            if self.cfg.hello_future_ms > 0
                && hello.client_time_ms > crate::util::unix_ms().saturating_add(self.cfg.hello_future_ms)
            {
                self.counters.hello_stale += 1;
                self.send_reject(now, src, &ticket, sid, reject_reason::STALE_HELLO);
                self.ev_hello_reject(now, room_id, slot, "future_time");
                return;
            }
            if !t.used && now > t.expires_us {
                self.send_reject(now, src, &ticket, sid, reject_reason::EXPIRED);
                self.ev_hello_reject(now, room_id, slot, "expired");
                return;
            }
        }
        if self.sessions.contains_key(&sid) || self.spect_has(sid) {
            // session id collision with another ticket's session
            self.counters.hello_replay += 1;
            return;
        }
        if hello.proto != PROTO_VERSION {
            self.send_reject(now, src, &ticket, sid, reject_reason::VERSION);
            self.ev_hello_reject(now, room_id, slot, "version");
            return;
        }
        let Some(room) = self.rooms.get_mut(&room_id) else {
            self.send_reject(now, src, &ticket, sid, reject_reason::ROOM_CLOSED);
            self.ev_hello_reject(now, room_id, slot, "room_closed");
            return;
        };
        let build = (hello.build_hash, hello.rom_sha1);
        // E12-2: the host (the PARENT) decides the room's build. A child that connects before the host is admitted
        // whatever its build (it only sets a provisional pin, which the spectator path reads); the host's HELLO then
        // replaces the pin and every child of another build gets REJECT BUILD_MISMATCH on its own link, never the host.
        // Once the host has pinned the room, a HELLO of another build is refused as before.
        let mut evict: Vec<u64> = Vec::new();
        if role_ == role::PARENT {
            match room.build {
                Some(b) if b != build && room.build_by_parent => {
                    self.send_reject(now, src, &ticket, sid, reject_reason::BUILD_MISMATCH);
                    self.ev_hello_reject(now, room_id, slot, "build_mismatch");
                    return;
                }
                _ if !room.build_by_parent => {
                    // provisional pin (set by an earlier child): evict every admitted child whose build differs from
                    // the host's, even when the pin already equals the host's build
                    for (sl, (sb, ss)) in room.slot_build.iter().zip(room.slot_session.iter()).enumerate() {
                        if let (Some(sb), Some(other)) = (sb, ss) {
                            if *sb != build && sl != slot as usize {
                                evict.push(*other);
                            }
                        }
                    }
                    room.build = Some(build);
                }
                _ => {}
            }
            room.build_by_parent = true;
        } else {
            match room.build {
                Some(b) if b != build && room.build_by_parent => {
                    self.send_reject(now, src, &ticket, sid, reject_reason::BUILD_MISMATCH);
                    self.ev_hello_reject(now, room_id, slot, "build_mismatch");
                    return;
                }
                None => room.build = Some(build),
                _ => {}
            }
        }
        room.slot_build[slot as usize] = Some(build);
        for other in evict {
            self.drop_session(now, other, DropWhy::BuildMismatch);
        }
        // accept: replace a previous live session of this ticket
        if let Some(old) = live {
            self.drop_session(now, old, DropWhy::Replaced);
        }
        let mut link = Link::new(self.cfg.link.clone(), sid, keys.s2c, keys.c2s);
        if link.receive(now, h, data).is_err() {
            return;
        }
        let mut ch = [0u8; 8];
        self.rand.fill(&mut ch);
        let mut s = Session {
            id: sid,
            addr: src,
            link,
            r_backlog: VecDeque::new(),
            r_backlog_bytes: 0,
            room: room_id,
            slot,
            role: role_,
            ticket_id: hello.ticket_id,
            path: PathState {
                validated: false,
                challenge: Some(ch),
                sent_us: now,
                tries: 1,
                bytes_in: data.len() as u64,
                bytes_out: 0,
                prev_addr: None,
            },
            stalled: false,
            items: Vec::new(),
            violations: 0,
            ds: None,
            ds_drain: None,
            hist: VecDeque::new(),
            hist_prev: Vec::new(),
        };
        // carry the slot's recent history over (M5): at most HIST_US old
        if let Some(room) = self.rooms.get_mut(&room_id) {
            let mut prev = std::mem::take(&mut room.slot_hist[slot as usize]);
            prev.retain(|seg| seg.back().map_or(false, |x| now.saturating_sub(x.0) <= HIST_US));
            s.hist_prev = prev;
        }
        let w = self.welcome_record(role_, slot);
        s.items.push(OutItem {
            bytes: encode_framed(None, &w),
            prio: prio::CONTROL,
            key: 0,
            origin_us: 0,
        });
        s.items.push(OutItem {
            bytes: encode_framed(None, &Record::PathChallenge(ch)),
            prio: prio::CONTROL,
            key: 0,
            origin_us: 0,
        });
        // current beacon for scanners
        if let Some(room) = self.rooms.get(&room_id) {
            if role_ == role::CHILD {
                if let Some((_, framed)) = &room.beacon {
                    s.items.push(OutItem {
                        bytes: framed.clone(),
                        prio: prio::U,
                        key: 0,
                        origin_us: 0,
                    });
                }
            }
        }
        self.sessions.insert(sid, s);
        {
            let t = self.tickets.get_mut(&hello.ticket_id).unwrap();
            t.live = Some(sid);
            t.used = true;
            t.last_hello_ms = hello.client_time_ms;
        }
        if let Some(room) = self.rooms.get_mut(&room_id) {
            room.slot_session[slot as usize] = Some(sid);
        }
        self.counters.hello_ok += 1;
        self.counters.sessions_created += 1;
        self.log(|| format!("session {:016x} room {} slot {} role {} from {}", sid, room_id, slot, role_, src));
        self.member_event(now, room_id, slot, member_event::JOINED, 0, 0);
        self.events.push(RelayEvent::MemberState {
            room: room_id,
            slot,
            state: "connected",
            rtt_ms: 0,
        });
        if self.cfg.evlog {
            self.evlog.bound(room_id, slot);
            let r = if role_ == role::PARENT { "parent" } else { "child" };
            self.ev(now, room_id, "bind", vec![("slot", slot.into()), ("role", r.into()), ("re", live.is_some().into())]);
        }
    }

    fn welcome_record(&self, role_: u8, slot: u8) -> Record {
        Record::Welcome(Welcome {
            proto: PROTO_VERSION,
            role: role_,
            slot,
            mode: self.cfg.mode,
            max_stations: MAX_STATIONS as u8,
            t_drop_ms: (self.cfg.t_drop_us / 1000) as u32,
            server_flags: if self.cfg.party { server_flags::PARTY } else { 0 },
        })
    }

    // ---------------------------------------------------------- helpers

    fn violation(&mut self, now: u64, sid: u64, what: &'static str) {
        self.counters.violations += 1;
        let over = if let Some(s) = self.sessions.get_mut(&sid) {
            s.violations += 1;
            s.violations > self.cfg.max_violations
        } else {
            false
        };
        if self.cfg.log {
            eprintln!("[relay] violation by {:016x}: {}", sid, what);
        }
        if over {
            self.drop_session(now, sid, DropWhy::Violation);
        }
    }

    /// Queue an R record for session `sid`: straight into the link's R
    /// window when it has room and nothing is waiting, else at the end of
    /// the session's backlog (FIFO, so per-link order is kept).
    fn queue_r(&mut self, now: u64, sid: u64, rec: Record, tag: u64, sparse: bool, origin: u64) -> bool {
        let (max_n, max_b) = (self.cfg.r_backlog_max, self.cfg.r_backlog_max_bytes);
        let over = match self.sessions.get_mut(&sid) {
            None => return false,
            Some(s) => {
                if s.r_backlog.is_empty() {
                    let before = s.link.r_unacked_bytes();
                    if s.link.queue_r(&rec, tag, sparse, origin).is_ok() {
                        // R-1d: what all R lanes hold (checked after the datagram)
                        self.r_held_ub += s.link.r_unacked_bytes() - before + R_REC_OVERHEAD;
                        return true;
                    }
                }
                let len = encode_framed(Some(0), &rec).len();
                if s.r_backlog.len() >= max_n || s.r_backlog_bytes + len > max_b {
                    true
                } else {
                    self.r_held_ub += len + R_REC_OVERHEAD;
                    s.r_backlog_bytes += len;
                    s.r_backlog.push_back(Backlogged {
                        rec,
                        tag,
                        sparse,
                        origin,
                        len,
                    });
                    self.counters.r_backlogged += 1;
                    self.counters.r_backlog_peak = self.counters.r_backlog_peak.max(s.r_backlog.len() as u64);
                    false
                }
            }
        };
        if over {
            self.counters.r_cap_violations += 1;
            self.drop_session(now, sid, DropWhy::QueueCap);
            return false;
        }
        true
    }

    /// R-1d: bytes held on a session's R lanes (see `R_REC_OVERHEAD`).
    fn r_held_of(s: &Session) -> usize {
        s.r_backlog_bytes
            + s.r_backlog.len() * R_REC_OVERHEAD
            + s.link.r_unacked_bytes()
            + s.link.r_unacked() * R_REC_OVERHEAD
            + s.link.r_in_buffered() * R_IN_REC_BYTES
    }

    /// R-1d: all sessions' R lanes together hold at most `cfg.r_held_max`.
    /// Above it the sessions holding the most are disconnected (QUEUE_CAP),
    /// largest first, until the rest holds at most 3/4 of it. Recounts
    /// `r_held_ub`. Called at every poll and after a datagram that took the
    /// running total over the bound.
    fn r_held_check(&mut self, now: u64) {
        let total: usize = self.sessions.values().map(Self::r_held_of).sum();
        self.r_held_ub = total;
        if total <= self.cfg.r_held_max {
            return;
        }
        let mut by_size: Vec<(usize, u64)> = self.sessions.values().map(|s| (Self::r_held_of(s), s.id)).collect();
        by_size.sort_unstable_by(|a, b| b.cmp(a));
        let low = self.cfg.r_held_max / 4 * 3;
        let mut left = total;
        for (held, sid) in by_size {
            if left <= low {
                break;
            }
            left -= held;
            self.counters.r_cap_violations += 1;
            self.counters.mem.r_held_drops += 1;
            self.drop_session(now, sid, DropWhy::QueueCap);
        }
        self.r_held_ub = self.sessions.values().map(Self::r_held_of).sum();
    }

    /// One automatic-L history sample per datagram with a new highest seq;
    /// the history keeps HIST_US (>= the 60 s automatic L uses, PLAN §3.6),
    /// with a hard cap for memory. R-1d: the oldest entries go before the
    /// push (the same entries stay as with push-then-trim), so a full
    /// history keeps HIST_MAX slots (256 KB) instead of doubling to 512 KB;
    /// and it grows only while all histories fit `cfg.hist_bytes_max`
    /// (otherwise it keeps its capacity and drops its oldest entry).
    fn hist_push(&mut self, now: u64, sid: u64, seq: u32) {
        let (full, cap) = {
            let s = self.sessions.get_mut(&sid).unwrap();
            if !s.hist.back().map_or(true, |x| x.1 < seq) {
                return;
            }
            while s.hist.len() >= HIST_MAX || s.hist.front().map_or(false, |x| now.saturating_sub(x.0) > HIST_US) {
                s.hist.pop_front();
            }
            (s.hist.len() == s.hist.capacity(), s.hist.capacity())
        };
        let grow = !full || cap == 0 || self.hist_may_grow(now, cap * HIST_ENTRY_BYTES);
        let s = self.sessions.get_mut(&sid).unwrap();
        if !grow {
            s.hist.pop_front();
        }
        s.hist.push_back((now, seq, s.link.rtt.latest_us() as u32));
        self.hist_bytes_ub += (s.hist.capacity() - cap) * HIST_ENTRY_BYTES;
    }

    /// R-1d: may a live history grow by `add` bytes within
    /// `cfg.hist_bytes_max`? `hist_bytes_ub` only adds growth, so a no is
    /// checked against an exact recount (at most every HIST_RECOUNT_US).
    fn hist_may_grow(&mut self, now: u64, add: usize) -> bool {
        let max = self.cfg.hist_bytes_max;
        if self.hist_bytes_ub + add <= max {
            return true;
        }
        if self.hist_recount_us.map_or(true, |t| now.saturating_sub(t) >= HIST_RECOUNT_US) {
            self.hist_recount_us = Some(now);
            self.hist_bytes_ub = self.hist_bytes();
            if self.hist_bytes_ub + add <= max {
                return true;
            }
        }
        self.counters.mem.hist_refused += 1;
        false
    }

    /// R-1d: bytes allocated by all automatic-L histories (every session's
    /// live and earlier segments, every room's parked segments).
    fn hist_bytes(&self) -> usize {
        let seg = |h: &VecDeque<(u64, u32, u32)>| h.capacity() * HIST_ENTRY_BYTES;
        let live: usize = self.sessions.values().map(|s| seg(&s.hist) + s.hist_prev.iter().map(seg).sum::<usize>()).sum();
        let parked: usize = self.rooms.values().flat_map(|r| r.slot_hist.iter().flatten()).map(seg).sum();
        live + parked
    }

    fn queue_item(&mut self, sid: u64, rec: &Record, prio_: u8, origin: u64) {
        if let Some(s) = self.sessions.get_mut(&sid) {
            if s.items.len() >= 128 {
                // latest-wins lanes: drop the oldest unreliable item
                if let Some(pos) = s.items.iter().position(|i| i.prio >= prio::U) {
                    s.items.remove(pos);
                } else {
                    return;
                }
            }
            s.items.push(OutItem {
                bytes: encode_framed(None, rec),
                prio: prio_,
                key: 0,
                origin_us: origin,
            });
        }
    }

    fn member_event(&mut self, now: u64, room: u32, slot: u8, event: u8, reason: u8, silent_ms: u16) {
        let Some(r) = self.rooms.get(&room) else {
            return;
        };
        let aid = r.slot_aid[slot as usize].unwrap_or(NO_AID);
        let ae = r.slot_aid[slot as usize]
            .and_then(|a| r.assoc[a as usize].as_ref().map(|x| x.assoc_epoch))
            .unwrap_or(0);
        let targets: Vec<u64> = r
            .slot_session
            .iter()
            .enumerate()
            .filter(|(s, _)| *s != slot as usize)
            .filter_map(|(_, x)| *x)
            .collect();
        let rec = Record::MemberEvent(MemberEvent {
            slot,
            aid,
            event,
            reason,
            silent_ms,
            assoc_epoch: ae,
        });
        for t in targets {
            self.queue_r(now, t, rec.clone(), 0, false, 0);
        }
    }

    fn drop_session(&mut self, now: u64, sid: u64, why: DropWhy) {
        let Some(mut s) = self.sessions.remove(&sid) else {
            return;
        };
        match why {
            DropWhy::Timeout => self.counters.sessions_timeout += 1,
            DropWhy::Left | DropWhy::BuildMismatch => self.counters.sessions_left += 1,
            DropWhy::Replaced => self.counters.sessions_replaced += 1,
            DropWhy::Violation | DropWhy::QueueCap => self.counters.sessions_violation += 1,
            DropWhy::RoomClosed => self.counters.sessions_room_closed += 1,
        }
        self.log(|| format!("drop session {:016x} slot {} ({:?})", sid, s.slot, why));
        if self.cfg.evlog {
            let silent_ms = now.saturating_sub(s.link.last_rx_us) / 1000;
            let r = if s.role == role::PARENT { "parent" } else { "child" };
            self.ev(
                now,
                s.room,
                "drop",
                vec![
                    ("slot", s.slot.into()),
                    ("why", why.name().into()),
                    ("silent_ms", silent_ms.into()),
                    ("role", r.into()),
                    ("ds", s.ds.is_some().into()),
                ],
            );
        }
        if why == DropWhy::Left {
            self.events.push(RelayEvent::MemberLeft { room: s.room, slot: s.slot });   // 3.5 VI-1
        }
        let bye = match why {
            DropWhy::Replaced => Some(bye_reason::REPLACED),
            DropWhy::Violation => Some(bye_reason::PROTOCOL),
            DropWhy::QueueCap => Some(bye_reason::QUEUE_CAP),
            DropWhy::RoomClosed => Some(bye_reason::ROOM_CLOSED),
            DropWhy::Timeout => Some(bye_reason::TIMEOUT),
            DropWhy::Left => None,
            DropWhy::BuildMismatch => Some(0),
        };
        if let Some(reason) = bye {
            // E12-2: a child of another build than its host's gets the REJECT of the HELLO path (on its own link)
            let rec = if why == DropWhy::BuildMismatch {
                Record::Reject(Reject { reason: reject_reason::BUILD_MISMATCH })
            } else {
                Record::Bye(Bye { reason })
            };
            let item = OutItem {
                bytes: encode_framed(None, &rec),
                prio: prio::CONTROL,
                key: 0,
                origin_us: 0,
            };
            for d in s.link.build(now, vec![item], false, None).datagrams {
                self.out.push(Outgoing {
                    dst: s.addr,
                    bytes: d.bytes,
                    origin_us: 0,
                });
            }
        }
        if let Some(t) = self.tickets.get_mut(&s.ticket_id) {
            if t.live == Some(sid) {
                t.live = None;
            }
            t.retired.push_back(sid);
            if t.retired.len() > 32 {
                t.retired.pop_front();
            }
        }
        let room_id = s.room;
        if let Some(room) = self.rooms.get_mut(&room_id) {
            if room.slot_session[s.slot as usize] == Some(sid) {
                room.slot_session[s.slot as usize] = None;
            }
            // keep this slot's history for its next session (M5): the
            // lobby -> match hop needs the one previous leg (a runner opens
            // a new relay session at every WM INITIALIZE); 65 s time-
            // retention kept ~1-2 before. R-1d: keep only the newest leg
            // (cap 4 -> 1), so a seat holds at most a live + a parked
            // segment. Evidence: no relay room-slot was ever re-bound, so
            // no honest L ever used more than one segment here.
            let mut segs = std::mem::take(&mut s.hist_prev);
            let mut last = std::mem::take(&mut s.hist);
            // R-1d: a parked history never grows again (same entries)
            last.shrink_to_fit();
            segs.push(last);
            segs.retain(|seg| seg.back().map_or(false, |x| now.saturating_sub(x.0) <= HIST_US));
            while segs.len() > 1 {
                segs.remove(0);
            }
            room.slot_hist[s.slot as usize] = segs;
        }
        if s.role == role::CHILD {
            let origin = if why == DropWhy::Left {
                disassoc_origin::CHILD
            } else {
                disassoc_origin::RELAY_TIMEOUT
            };
            self.child_gone(now, room_id, s.slot, origin);
        } else if !matches!(why, DropWhy::Replaced | DropWhy::RoomClosed)
            && self.room_hostmig(room_id)
            && self.host_statue(now, room_id, s.slot, s.ds.as_ref().map(|d| d.epoch), why, s.ticket_id)
        {
            // V3-HOSTMIG F2: the relay plays aid 0 from now on
        } else {
            // V3-HOSTMIG F2: the lobby hears of a parent lost mid-BSS (not a
            // routine re-init, not after its RESET/ENDED)
            let parent_lost = !matches!(why, DropWhy::Replaced | DropWhy::RoomClosed)
                && self.rooms.get(&room_id).map_or(false, |r| r.hostmig && r.started);
            if self.cfg.evlog && why != DropWhy::RoomClosed {
                let (ds, kids) = self
                    .rooms
                    .get(&room_id)
                    .map_or((false, 0), |r| (r.ds.is_some(), r.sessions().len()));
                self.ev(now, room_id, "host_gone", vec![("why", why.name().into()), ("ds", ds.into()), ("kids", kids.into())]);
            }
            self.parent_gone(now, room_id);
            if parent_lost {
                self.counters.hostmig.parent_lost += 1;
                self.events.push(RelayEvent::ParentLost { room: room_id, slot: s.slot });
            }
        }
        let ev = if why == DropWhy::Left {
            member_event::LEFT
        } else {
            member_event::GONE
        };
        self.member_event(now, room_id, s.slot, ev, why as u8, 0);
        self.events.push(RelayEvent::MemberState {
            room: room_id,
            slot: s.slot,
            state: "gone",
            rtt_ms: 0,
        });
        if let Some(room) = self.rooms.get(&room_id) {
            if room.sessions().is_empty() {
                self.events.push(RelayEvent::RoomEmpty(room_id));
            }
        }
        // a routine leave / WM re-init reports its RTT with the room's close
        if self.cfg.evlog && !matches!(why, DropWhy::Left | DropWhy::Replaced) && self.evlog.rtt_take(room_id, s.slot) {
            self.ev_rtt(now, room_id, s.slot);
        }
    }

    /// A child's association ends because of the child (`origin` CHILD: its
    /// DISASSOC, a re-association, its BYE) or because the relay dropped it
    /// (RELAY_TIMEOUT: T_drop, replaced session, violation). The parent is
    /// told with a DISASSOC queued behind everything already queued for it.
    /// M3b (M3a VERIFY_FINAL review item 1): when the CHILD leaves, its
    /// WM_REPLYs still queued on the parent's link are kept -- the child's
    /// runner reported those packets SUCCESS when the replies went out, and
    /// on air a reply precedes the deauthentication -- so they reach the
    /// parent before the DISASSOC; layer A delivers their data and then the
    /// DISCONNECTED. Only parent-initiated teardown, RESET/ENDED and a relay
    /// drop void them.
    fn child_gone(&mut self, now: u64, room_id: u32, slot: u8, origin: u8) {
        if self.k1_statue(now, room_id, slot, origin) {
            self.party_owner_gone(now, room_id, slot, origin, true);
            return;
        }
        self.spect_child_left(room_id, slot, origin);
        let (aid, parent, bss, ae) = {
            let Some(room) = self.rooms.get_mut(&room_id) else {
                return;
            };
            room.pending.retain(|p| p.child_slot != slot);
            let Some(aid) = room.slot_aid[slot as usize] else {
                return;
            };
            let ae = room.assoc[aid as usize].as_ref().map(|a| a.assoc_epoch).unwrap_or(0);
            (aid, room.parent_sid(), room.bss_epoch, ae)
        };
        if let Some(p) = parent {
            self.queue_r(
                now,
                p,
                Record::Disassoc(Disassoc {
                    bss_epoch: bss,
                    assoc_epoch: ae,
                    aid,
                    origin,
                    reason: 3,
                    child_slot: slot,
                }),
                0,
                true,
                now,
            );
        }
        let keep_replies = origin == disassoc_origin::CHILD;
        self.cleanup_assoc_ex(now, room_id, aid, None, keep_replies);
        self.party_owner_gone(now, room_id, slot, origin, false);
    }

    /// K1: is `sid` a child member of a running (open, not halted)
    /// DataSharing session whose loss would make a statue?
    fn k1_eligible(&self, sid: u64) -> bool {
        if !self.cfg.k1_statue {
            return false;
        }
        let Some(s) = self.sessions.get(&sid) else {
            return false;
        };
        if s.role != role::CHILD {
            return false;
        }
        let Some(sd) = s.ds.as_ref() else {
            return false;
        };
        let Some(room) = self.rooms.get(&s.room) else {
            return false;
        };
        match room.ds.as_ref() {
            Some(ds) => {
                ds.epoch == sd.epoch
                    && !ds.seq.is_halted()
                    && ds.seq.member_kj(sd.aid).is_some()
                    && room.slot_aid[s.slot as usize] == Some(sd.aid)
                    && ds.data_len as usize == dsseq::K1_RECORD_LEN
            }
            None => false,
        }
    }

    /// K1: the child in `slot` is gone (any reason) while it is a member of
    /// the room's running DataSharing session: make it a statue instead of
    /// telling the parent. Returns false when K1 does not apply (then the
    /// native path runs: DISASSOC to the parent, sequencer halt).
    fn k1_statue(&mut self, now: u64, room_id: u32, slot: u8, origin: u8) -> bool {
        if !self.cfg.k1_statue {
            return false;
        }
        let (aid, ae, parent, csid) = {
            let Some(room) = self.rooms.get(&room_id) else {
                return false;
            };
            let Some(aid) = room.slot_aid[slot as usize] else {
                return false;
            };
            let Some(a) = room.assoc[aid as usize].as_ref() else {
                return false;
            };
            // V3-HOSTMIG F2: under a host statue there is no parent session
            let parent = room.parent_sid();
            if parent.is_none() && room.hs.is_none() {
                return false;
            }
            let running = room.started
                && room.ds.as_ref().map_or(false, |d| {
                    !d.seq.is_halted() && d.seq.member_kj(aid).is_some() && !d.seq.is_statue(aid)
                });
            if !running {
                return false;
            }
            (aid, a.assoc_epoch, parent, room.slot_session[slot as usize])
        };
        let res = {
            let ds = self.rooms.get_mut(&room_id).unwrap().ds.as_mut().unwrap();
            let r = ds.seq.set_statue(aid);
            if let Ok(sets) = &r {
                for set in sets {
                    push_ring(ds, set, now);
                }
            }
            r
        };
        let sets = match res {
            Ok(sets) => sets,
            Err(e) => {
                self.counters.k1_fallback_native += 1;
                eprintln!(
                    "[relay] room {} K1: slot {} (aid {}) lost in the match but cannot be a statue ({:?}): native path",
                    room_id, slot, aid, e
                );
                if self.cfg.evlog {
                    let err = crate::evlog::cut_chars(&format!("{:?}", e), 60);
                    self.ev(now, room_id, "k1_fallback", vec![("slot", slot.into()), ("aid", aid.into()), ("err", err.into())]);
                }
                return false;
            }
        };
        self.counters.k1_statues += 1;
        self.counters.ds_sets_composed += sets.len() as u64;
        self.spect_statue(room_id, spect_wire::ev::K1, aid, &sets);
        let catchup = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            room.pending.retain(|p| p.child_slot != slot);
            room.slot_aid[slot as usize] = None;
            match room.assoc[aid as usize].as_mut() {
                Some(a) => {
                    a.statue = true;
                    // K1-RACE: the rounds it had not answered (the newest is
                    // the host's round in flight), then the counters as if
                    // it had answered them
                    let n = a.rounds_out.saturating_sub(a.replies_in).min(K1_CATCHUP_ROUNDS as u64) as u32;
                    let n = n.min(a.last_round_out.saturating_sub(a.last_reply_round));
                    let last = a.last_round_out;
                    a.replies_in = a.rounds_out;
                    a.last_reply_round = last.max(a.last_reply_round);
                    if n == 0 {
                        Vec::new()
                    } else {
                        (last - n + 1..=last).collect::<Vec<u32>>()
                    }
                }
                None => Vec::new(),
            }
        };
        // the child's own session, when it still exists (it sent DISASSOC
        // itself): flush what depends on its association, as a normal leave
        if let Some(c) = csid {
            if let Some(s) = self.sessions.get_mut(&c) {
                let pred = |t: u8, tag: u64| t == rt::WM_ROUND && tag == ae as u64;
                s.link.void_r(pred);
                purge_backlog(s, pred);
                s.ds = None;
            }
        }
        // K1-RACE (v2.2 polish 1): its unanswered rounds get the statue's
        // empty reply now, ahead of the RESUMED below; otherwise the host
        // waits T_gate for the round in flight and the 4.5 s drop + 0.5 s
        // pass the game's 5 s mpLifeTime (the match ends for everybody)
        let tag = ((aid as u64) << 32) | ae as u64;
        let bss = self.rooms[&room_id].bss_epoch;
        // V3-HOSTMIG F2: no parent (a host statue) = nobody to answer or tell
        for round in catchup.iter().filter(|_| parent.is_some()) {
            self.counters.k1_ghost_replies += 1;
            self.queue_r(
                now,
                parent.unwrap(),
                Record::WmReply(WmReply { bss_epoch: bss, assoc_epoch: ae, round: *round, aid, pkts: Vec::new() }),
                tag,
                false,
                now,
            );
        }
        // the parent had this child STALLED (layer A: not waited for); the
        // relay answers for it from now on
        if let Some(parent) = parent {
            self.queue_r(
                now,
                parent,
                Record::MemberEvent(MemberEvent {
                    slot,
                    aid,
                    event: member_event::RESUMED,
                    reason: 0,
                    silent_ms: 0,
                    assoc_epoch: ae,
                }),
                0,
                false,
                0,
            );
        }
        if !sets.is_empty() {
            let sids = self.rooms[&room_id].sessions();
            for x in sids {
                if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                    sd.scan_needed = true;
                }
            }
        }
        eprintln!(
            "[relay] room {} K1: slot {} (aid {}, origin {}) gone in the match: statue (sets unblocked {}, rounds answered {})",
            room_id, slot, aid, origin, sets.len(), catchup.len()
        );
        if self.cfg.evlog {
            self.ev(
                now,
                room_id,
                "k1_statue",
                vec![("slot", slot.into()), ("aid", aid.into()), ("origin", origin_name(origin).into()), ("sets", sets.len().into())],
            );
        }
        true
    }

    /// V3-HOSTMIG F2: host migration is on for `room_id`.
    fn room_hostmig(&self, room_id: u32) -> bool {
        self.rooms.get(&room_id).map_or(false, |r| r.hostmig)
    }

    /// V3-HOSTMIG F2: `room` could take a host statue now: hostmig, no
    /// statue yet, the BSS started, DataSharing open, not halted, 32-byte
    /// records, at least `host_statue_min_live` live real children.
    fn hs_room_ok(&self, room: &Room) -> bool {
        room.hostmig
            && room.hs.is_none()
            && room.started
            && room.ds.as_ref().map_or(false, |d| !d.seq.is_halted() && d.data_len as usize == dsseq::K1_RECORD_LEN)
            && hs_live(room) >= 1
            && hs_live_players(room) >= self.cfg.host_statue_min_live.max(1)
    }

    /// V3-HOSTMIG F2: is `sid` a parent whose loss now would make a host
    /// statue (a member of the room's running DataSharing session)?
    fn hs_eligible(&self, sid: u64) -> bool {
        let Some(s) = self.sessions.get(&sid) else {
            return false;
        };
        if s.role != role::PARENT {
            return false;
        }
        let Some(room) = self.rooms.get(&s.room) else {
            return false;
        };
        self.hs_room_ok(room)
            && match (room.ds.as_ref(), s.ds.as_ref()) {
                (Some(d), Some(sd)) => sd.epoch == d.epoch,
                _ => false,
            }
    }

    /// V3-HOSTMIG F2 (module doc): the parent in `slot` (session ticket
    /// `ticket_id`, DataSharing epoch `pds`) is gone. Makes the host statue
    /// and returns true, or returns false (native `parent_gone`) when it
    /// does not apply.
    fn host_statue(&mut self, now: u64, room_id: u32, slot: u8, pds: Option<u32>, why: DropWhy, ticket_id: [u8; 16]) -> bool {
        let refuse = |me: &mut Self, w: String| {
            me.counters.hostmig.refused += 1;
            eprintln!("[relay] room {} HOSTMIG: parent slot {} lost: no host statue ({}): native path", room_id, slot, w);
            if me.cfg.evlog {
                let w = crate::evlog::cut_chars(&w, 60);
                me.ev(now, room_id, "host_statue_refused", vec![("slot", slot.into()), ("why", w.into())]);
            }
            false
        };
        let (ok, live, real_live, epoch_ok) = {
            let Some(room) = self.rooms.get(&room_id) else {
                return false;
            };
            let epoch_ok = match (room.ds.as_ref(), pds) {
                (Some(d), Some(e)) => d.epoch == e,
                _ => false,
            };
            let ok = room.hs.is_none()
                && room.started
                && room.ds.as_ref().map_or(false, |d| !d.seq.is_halted() && d.data_len as usize == dsseq::K1_RECORD_LEN);
            (ok, hs_live_players(room), hs_live(room), epoch_ok)
        };
        if !ok || !epoch_ok {
            return refuse(self, "no running DataSharing session of this parent".into());
        }
        let min_live = self.cfg.host_statue_min_live.max(1);
        if real_live < 1 || live < min_live {
            // the message text of a room without virtual stations stays as it was
            let w = if live == real_live { format!("{} live children < min {}", live, min_live) } else { format!("{} live players ({} real) < min {}", live, real_live, min_live) };
            return refuse(self, w);
        }
        let (res, parent_f2) = {
            let ds = self.rooms.get_mut(&room_id).unwrap().ds.as_mut().unwrap();
            let parent_f2 = ds.seq.parent_last_flag2();
            let r = ds.seq.set_host_statue(min_live);
            if let Ok((sets, _)) = &r {
                for set in sets {
                    push_ring(ds, set, now);
                }
            }
            (r, parent_f2)
        };
        let (sets, flag2) = match res {
            Ok(x) => x,
            Err(e) => return refuse(self, format!("sequencer: {:?}", e)),
        };
        self.counters.hostmig.statues += 1;
        self.counters.ds_sets_composed += sets.len() as u64;
        self.spect_statue(room_id, spect_wire::ev::HOST_STATUE, 0, &sets);
        let f2_mismatch = parent_f2.map_or(false, |f| f != 0 && f != flag2);
        if f2_mismatch {
            self.counters.hostmig.flag2_mismatch += 1;
        }
        // the old host never rebinds into the statue's seat
        if let Some(t) = self.tickets.get_mut(&ticket_id) {
            t.retired_statue = true;
        }
        let (lead, members) = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let lead = room.ds.as_ref().and_then(|d| d.seq.lead_aid());
            let members = room.ds.as_ref().map_or(0, |d| d.seq.members_bitmap());
            let round = room.assoc.iter().flatten().map(|a| a.last_round_out).max().unwrap_or(0);
            let flags = room.hs_last_round.map_or(0, |x| x.1);
            room.hs = Some(HostStatueSnap {
                slot,
                since_us: now,
                why: why.name().to_string(),
                flag2,
                lead,
                period_us: crate::FRAME_US,
                round,
                flags,
                phantom_rounds: 0,
            });
            room.hs_next_us = now;
            (lead, members)
        };
        if !sets.is_empty() {
            let sids = self.rooms[&room_id].sessions();
            for x in sids {
                if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                    sd.scan_needed = true;
                }
            }
        }
        // V22: the parent's virtual stations stand as statues with it
        let origin = if why == DropWhy::Left { disassoc_origin::CHILD } else { disassoc_origin::RELAY_TIMEOUT };
        self.party_owner_gone(now, room_id, slot, origin, true);
        eprintln!(
            "[relay] room {} HOSTMIG: parent slot {} gone ({}) in the match: host statue (flag2 {:02x}, members {:02x}, lead aid {:?}, live {}, sets unblocked {})",
            room_id,
            slot,
            why.name(),
            flag2,
            members,
            lead,
            live,
            sets.len()
        );
        if self.cfg.evlog {
            self.ev(
                now,
                room_id,
                "host_statue",
                vec![
                    ("slot", slot.into()),
                    ("why", why.name().into()),
                    ("flag2", flag2.into()),
                    ("members", members.into()),
                    ("lead", lead.into()),
                    ("live", live.into()),
                    ("sets", sets.len().into()),
                    ("parent_flag2", parent_f2.into()),
                ],
            );
        }
        self.events.push(RelayEvent::HostStatue { room: room_id, slot });
        // the first synthetic round in the same poll as the decision
        self.phantom_rounds(now, room_id);
        true
    }

    /// V3-HOSTMIG F2: when due, one empty WM_ROUND to every live associated
    /// child (its own assoc_epoch, the room's bss_epoch, the next round
    /// number, the parent's last round flags), counted as `on_round` counts
    /// so the children's replies pass the reply checks.
    fn phantom_rounds(&mut self, now: u64, room_id: u32) {
        let (bss, round, flags, targets) = {
            let Some(room) = self.rooms.get_mut(&room_id) else {
                return;
            };
            let Some(hs) = room.hs.as_mut() else {
                return;
            };
            if now < room.hs_next_us {
                return;
            }
            // keep the cadence; after a long gap start it again from now
            room.hs_next_us = if now > room.hs_next_us + 4 * hs.period_us {
                now + hs.period_us
            } else {
                room.hs_next_us + hs.period_us
            };
            hs.round = hs.round.wrapping_add(1);
            hs.phantom_rounds += 1;
            let (round, flags) = (hs.round, hs.flags);
            let mut t: Vec<(u32, u64)> = Vec::new();
            for aid in 1..=MAX_AID {
                let Some(a) = room.assoc[aid as usize].as_mut() else {
                    continue;
                };
                if a.statue {
                    continue;
                }
                let Some(sid) = room.slot_session[a.slot as usize] else {
                    continue; // a virtual station: nobody answers for it
                };
                a.rounds_out += 1;
                a.last_round_out = a.last_round_out.max(round);
                t.push((a.assoc_epoch, sid));
            }
            (room.bss_epoch, round, flags, t)
        };
        self.counters.hostmig.phantom_rounds += 1;
        for (ae, sid) in targets {
            self.counters.hostmig.phantom_round_copies += 1;
            let rec = Record::WmRound(WmRound { bss_epoch: bss, assoc_epoch: ae, round, flags, pkts: Vec::new() });
            self.queue_r(now, sid, rec, ae as u64, false, now);
        }
    }

    /// V3-HOSTMIG F2 (poll): every host statue's synthetic rounds; a statue
    /// whose DataSharing session closed (halted by a native child loss) ends
    /// as `parent_gone` ends a parent.
    fn host_statue_poll(&mut self, now: u64) {
        let ids: Vec<u32> = self.rooms.iter().filter(|(_, r)| r.hs.is_some()).map(|(id, _)| *id).collect();
        for rid in ids {
            let ended = self.rooms.get(&rid).map_or(false, |r| r.ds.is_none());
            if !ended {
                self.phantom_rounds(now, rid);
                continue;
            }
            let slot = self.rooms.get_mut(&rid).and_then(|r| r.hs.take()).map_or(0, |h| h.slot);
            self.counters.hostmig.ended += 1;
            eprintln!("[relay] room {} HOSTMIG: DataSharing closed under the host statue: native end (LOST)", rid);
            if self.cfg.evlog {
                self.ev(now, rid, "host_statue_end", vec![("slot", slot.into()), ("why", "ds_closed".into())]);
            }
            let started = self.rooms.get(&rid).map_or(false, |r| r.started);
            self.parent_gone(now, rid);
            if started {
                self.counters.hostmig.parent_lost += 1;
                self.events.push(RelayEvent::ParentLost { room: rid, slot });
            }
        }
    }

    fn parent_gone(&mut self, now: u64, room_id: u32) {
        self.spect_parent_lost(room_id);
        let (children, bss) = {
            let Some(room) = self.rooms.get_mut(&room_id) else {
                return;
            };
            room.started = false;
            room.entry_open = false;
            room.beacon = None;
            (room.sessions(), room.bss_epoch)
        };
        let aids: Vec<u8> = (1..=MAX_AID)
            .filter(|a| {
                self.rooms
                    .get(&room_id)
                    .map_or(false, |r| r.assoc[*a as usize].is_some())
            })
            .collect();
        for a in aids {
            self.cleanup_assoc(now, room_id, a, None);
        }
        self.ds_close(now, room_id, ds_close_reason::HALTED);
        let pend: Vec<(u8, u16)> = self
            .rooms
            .get_mut(&room_id)
            .map(|r| r.pending.drain(..).map(|p| (p.child_slot, p.req.req_id)).collect())
            .unwrap_or_default();
        for (slot, req_id) in pend {
            self.assoc_fail(now, room_id, slot, req_id, bss, assoc_result::NO_PARENT);
        }
        let st = Record::ParentState(ParentState {
            bss_epoch: bss,
            state: parent_state::LOST,
            entry_open: false,
            max_entry: 0,
            parent_max: 0,
            child_max: 0,
            mac: [0; 6],
        });
        for c in children {
            self.queue_r(now, c, st.clone(), 0, true, now);
        }
        if let Record::ParentState(p) = &st {
            self.party_parent_state(now, room_id, p);
        }
        // Epochs are scoped to the parent's session (PROTOCOL.md §6): the
        // next parent session (e.g. the host's runner restarted) may count
        // bss_epoch and ds_epoch from 1 again. Old records cannot alias:
        // every association and DataSharing session of this parent is gone
        // (assoc_epoch keeps growing per room), and the children were told
        // LOST in order on their R lane before anything of the new parent.
        if let Some(room) = self.rooms.get_mut(&room_id) {
            room.bss_epoch = 0;
            room.last_ds_epoch = 0;
            room.cached_l = None;
            room.awaiting_parent_start = true;
            self.counters.epoch_resets += 1;
        }
    }

    /// Remove association `aid`; flush the per-link queues that depend on
    /// its assoc_epoch; halt DataSharing if it was a member.
    fn cleanup_assoc(&mut self, now: u64, room_id: u32, aid: u8, notify_child: Option<Disassoc>) {
        self.cleanup_assoc_ex(now, room_id, aid, notify_child, false)
    }

    /// `keep_replies`: the child left by itself; its queued WM_REPLYs stay on
    /// the parent's link (see child_gone).
    fn cleanup_assoc_ex(
        &mut self,
        now: u64,
        room_id: u32,
        aid: u8,
        notify_child: Option<Disassoc>,
        keep_replies: bool,
    ) {
        let (child_sid, parent_sid, ae) = {
            let Some(room) = self.rooms.get_mut(&room_id) else {
                return;
            };
            let Some(a) = room.assoc[aid as usize].take() else {
                return;
            };
            if a.statue {
                // K1: the statue's slot has no association of its own (a new
                // session there is not this child): nothing to tell or flush
                self.counters.k1_statues_removed += 1;
                eprintln!("[relay] room {} K1: statue aid {} (slot {}) removed", room_id, aid, a.slot);
                if self.cfg.evlog {
                    let f = vec![("slot", a.slot.into()), ("aid", aid.into())];
                    let ev = crate::evlog::Ev::new(now, Some(room.name.clone()), Some(room_id), "k1_removed", f);
                    self.evlog.push(ev);
                }
                (None, room.parent_sid(), a.assoc_epoch)
            } else {
                room.slot_aid[a.slot as usize] = None;
                (room.slot_session[a.slot as usize], room.parent_sid(), a.assoc_epoch)
            }
        };
        self.counters.disassoc += 1;
        if let Some(c) = child_sid {
            if let Some(s) = self.sessions.get_mut(&c) {
                let pred = |t: u8, tag: u64| t == rt::WM_ROUND && tag == ae as u64;
                s.link.void_r(pred);
                purge_backlog(s, pred);
            }
            if let Some(d) = notify_child {
                self.queue_r(now, c, Record::Disassoc(d), 0, true, now);
            }
            if let Some(s) = self.sessions.get_mut(&c) {
                s.ds = None;
            }
        }
        if let Some(p) = parent_sid {
            if keep_replies {
                self.counters.child_leave_replies_kept += 1;
            } else if let Some(s) = self.sessions.get_mut(&p) {
                let tag = ((aid as u64) << 32) | ae as u64;
                let pred = |t: u8, tg: u64| t == rt::WM_REPLY && tg == tag;
                s.link.void_r(pred);
                purge_backlog(s, pred);
            }
        }
        // DataSharing: losing a member halts the sequencer
        let halted = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            match room.ds.as_mut() {
                Some(ds) if ds.seq.member_kj(aid).is_some() => {
                    ds.seq.leave(aid);
                    true
                }
                _ => false,
            }
        };
        if halted {
            self.counters.ds_halted += 1;
            if self.cfg.evlog {
                self.ev(now, room_id, "ds_halt", vec![("why", "member_lost".into()), ("aid", aid.into()), ("slot", None::<u8>.into())]);
            }
            self.ds_close(now, room_id, ds_close_reason::HALTED);
        }
    }

    fn assoc_fail(&mut self, now: u64, room_id: u32, slot: u8, req_id: u16, bss: u32, result: u8) {
        let Some(c) = self.rooms.get(&room_id).and_then(|r| r.slot_session[slot as usize]) else {
            if self.party_is_virtual(room_id, slot) {
                self.party_assoc_fail(now, room_id, slot, req_id, bss, result);
            }
            return;
        };
        self.counters.assoc_fail += 1;
        self.queue_r(
            now,
            c,
            Record::AssocResp(AssocResp {
                bss_epoch: bss,
                assoc_epoch: 0,
                req_id,
                child_slot: slot,
                result,
                aid: 0,
                parent_max: 0,
                child_max: 0,
            }),
            0,
            true,
            now,
        );
    }

    // ---------------------------------------------------------- R lane

    fn handle_r(&mut self, now: u64, sid: u64, rec: Record) {
        let (room_id, slot, role_) = {
            let s = &self.sessions[&sid];
            (s.room, s.slot, s.role)
        };
        match (rec, role_) {
            (Record::Nop, _) => {}
            (Record::ParentState(p), role::PARENT) => self.on_parent_state(now, room_id, p),
            (Record::AssocReq(a), role::CHILD) => self.on_assoc_req(now, room_id, slot, a),
            (Record::AssocResp(a), role::PARENT) => self.on_assoc_resp(now, sid, room_id, a),
            (Record::Disassoc(d), role::PARENT) => self.on_parent_disassoc(now, sid, room_id, d),
            (Record::Disassoc(d), role::CHILD) => self.on_child_disassoc(now, room_id, slot, d),
            (Record::WmRound(r), role::PARENT) => self.on_round(now, sid, room_id, r),
            (Record::WmReply(r), role::CHILD) => self.on_reply(now, sid, room_id, slot, r),
            (Record::DsOpen(d), role::PARENT) => self.on_ds_open_parent(now, sid, room_id, d),
            (Record::DsOpen(d), role::CHILD) => self.on_ds_open_child(now, sid, room_id, d),
            (Record::DsClose(d), role::PARENT) => {
                let cur = self.rooms.get(&room_id).and_then(|r| r.ds.as_ref().map(|d| d.epoch));
                if cur == Some(d.ds_epoch) {
                    self.ds_close(now, room_id, ds_close_reason::PARENT_CLOSED);
                } else {
                    self.counters.stale_epoch_drops += 1;
                }
            }
            (Record::DsClose(_), role::CHILD) => {
                if let Some(s) = self.sessions.get_mut(&sid) {
                    if let Some(d) = s.ds.as_mut() {
                        d.started = false;
                    }
                }
            }
            _ => self.violation(now, sid, "R record not allowed for this role"),
        }
    }

    fn on_parent_state(&mut self, now: u64, room_id: u32, p: ParentState) {
        let (cur, started) = match self.rooms.get(&room_id) {
            Some(r) => (r.bss_epoch, r.started),
            None => return,
        };
        match p.state {
            parent_state::STARTED => {
                if p.bss_epoch < cur {
                    self.counters.stale_epoch_drops += 1;
                    return;
                }
                if started && p.bss_epoch > cur {
                    // START_PARENT of a new epoch without RESET: implicit reset
                    self.deauth_all(now, room_id, cur);
                }
                let room = self.rooms.get_mut(&room_id).unwrap();
                if p.bss_epoch > room.bss_epoch {
                    room.beacon = None;
                }
                room.bss_epoch = p.bss_epoch;
                room.started = true;
                room.awaiting_parent_start = false;
                room.entry_open = p.entry_open;
                room.max_entry = p.max_entry;
                room.parent_max = p.parent_max;
                room.child_max = p.child_max;
                self.spect_parent_started(room_id, p.bss_epoch, p.mac);
                self.forward_parent_state(now, room_id, &p);
                self.release_pending(now, room_id);
            }
            parent_state::ENTRY => {
                if p.bss_epoch != cur || !started {
                    self.counters.stale_epoch_drops += 1;
                    return;
                }
                self.rooms.get_mut(&room_id).unwrap().entry_open = p.entry_open;
                self.forward_parent_state(now, room_id, &p);
                self.release_pending(now, room_id);
            }
            parent_state::MP_STARTED | parent_state::MP_ENDED => {
                if p.bss_epoch != cur {
                    self.counters.stale_epoch_drops += 1;
                    return;
                }
                let room = self.rooms.get_mut(&room_id).unwrap();
                if p.parent_max != 0 {
                    room.parent_max = p.parent_max;
                }
                if p.child_max != 0 {
                    room.child_max = p.child_max;
                }
                self.forward_parent_state(now, room_id, &p);
            }
            parent_state::RESET | parent_state::ENDED => {
                if p.bss_epoch != cur {
                    self.counters.stale_epoch_drops += 1;
                    return;
                }
                if self.room_hostmig(room_id) {
                    // V3-HOSTMIG F2, plan finding 1 / HM-E4: a RESET (the
                    // in-game Quit) always takes the native path; an ENDED
                    // with DataSharing still open (no RESET before it: an
                    // app teardown) is the parent's drop: a host statue
                    let (ds_open, psid) = self.rooms.get(&room_id).map_or((false, None), |r| {
                        (r.ds.as_ref().map_or(false, |d| !d.seq.is_halted()), r.parent_sid())
                    });
                    if self.cfg.evlog {
                        let st = if p.state == parent_state::RESET { "reset" } else { "ended" };
                        self.ev(now, room_id, "parent_state", vec![("state", st.into()), ("ds_open", ds_open.into()), ("started", started.into())]);
                    }
                    if p.state == parent_state::ENDED && started && ds_open {
                        if let Some(ps) = psid.filter(|x| self.hs_eligible(*x)) {
                            self.counters.hostmig.ended_ds_open += 1;
                            self.drop_session(now, ps, DropWhy::Left);
                            return;
                        }
                    }
                }
                self.deauth_all(now, room_id, cur);
                let room = self.rooms.get_mut(&room_id).unwrap();
                room.started = false;
                room.entry_open = false;
                room.beacon = None;
                self.forward_parent_state(now, room_id, &p);
            }
            _ => {
                // LOST is relay-generated only
                if let Some(ps) = self.rooms.get(&room_id).and_then(|r| r.parent_sid()) {
                    self.violation(now, ps, "PARENT_STATE LOST from runner");
                }
            }
        }
    }

    fn forward_parent_state(&mut self, now: u64, room_id: u32, p: &ParentState) {
        let Some(room) = self.rooms.get(&room_id) else {
            return;
        };
        let targets: Vec<u64> = (0..8)
            .filter(|&s| room.slot_role[s] == Some(role::CHILD))
            .filter_map(|s| room.slot_session[s])
            .collect();
        for t in targets {
            self.queue_r(now, t, Record::ParentState(p.clone()), 0, true, now);
        }
        self.party_parent_state(now, room_id, p);
    }

    /// RESET / END_PARENT / implicit epoch change: deauth every child of
    /// epoch `bss` (reason 3), clear the beacon cache, close DataSharing.
    /// M6 fix: DataSharing is closed first, with the last composed set
    /// (DS_CLOSE FINAL), so the close precedes each child's DISASSOC on its
    /// R lane and the child consumes every set the host committed before it
    /// applies the deauthentication (PLAN §8.1 M6 ruling 1; before, the
    /// DISASSOC came first and the children's unconsumed sets were lost).
    fn deauth_all(&mut self, now: u64, room_id: u32, bss: u32) {
        self.ds_close(now, room_id, ds_close_reason::RESET);
        let aids: Vec<(u8, u8, u32)> = {
            let Some(room) = self.rooms.get(&room_id) else {
                return;
            };
            (1..=MAX_AID)
                .filter_map(|a| room.assoc[a as usize].as_ref().map(|x| (a, x.slot, x.assoc_epoch)))
                .collect()
        };
        for (aid, slot, ae) in aids {
            self.cleanup_assoc(
                now,
                room_id,
                aid,
                Some(Disassoc {
                    bss_epoch: bss,
                    assoc_epoch: ae,
                    aid,
                    origin: disassoc_origin::PARENT,
                    reason: 3,
                    child_slot: slot,
                }),
            );
        }
        // pending requests for the old epoch are stale
        let stale: Vec<(u8, u16)> = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            room.beacon = None;
            let mut v = Vec::new();
            room.pending.retain(|p| {
                if p.req.bss_epoch <= bss {
                    v.push((p.child_slot, p.req.req_id));
                    false
                } else {
                    true
                }
            });
            v
        };
        for (slot, req) in stale {
            self.assoc_fail(now, room_id, slot, req, bss, assoc_result::STALE);
        }
    }

    fn on_assoc_req(&mut self, now: u64, room_id: u32, slot: u8, a: AssocReq) {
        self.counters.assoc_req += 1;
        let csid = self.rooms.get(&room_id).and_then(|r| r.slot_session[slot as usize]);
        if (a.child_slot != NO_SLOT && a.child_slot != slot) || a.assoc_epoch != 0 {
            if let Some(c) = csid {
                self.violation(now, c, "ASSOC_REQ fields");
            }
            return;
        }
        // K1: the station of a statue never comes back into that match
        if self.rooms.get(&room_id).map_or(false, |r| {
            r.assoc.iter().flatten().any(|a| a.statue && a.slot == slot)
        }) {
            let bss = self.rooms[&room_id].bss_epoch;
            self.counters.k1_assoc_refused += 1;
            if let Some(room) = self.rooms.get_mut(&room_id) {
                room.pending.retain(|p| p.child_slot != slot);
            }
            self.assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::REFUSED);
            return;
        }
        // V3-HOSTMIG F2: nobody can accept an association under a host statue
        if self.rooms.get(&room_id).map_or(false, |r| r.hs.is_some()) {
            let bss = self.rooms[&room_id].bss_epoch;
            self.counters.hostmig.assoc_refused += 1;
            if let Some(room) = self.rooms.get_mut(&room_id) {
                room.pending.retain(|p| p.child_slot != slot);
            }
            self.assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::REFUSED);
            return;
        }
        // an association still in place: the child re-associates
        if self
            .rooms
            .get(&room_id)
            .map_or(false, |r| r.slot_aid[slot as usize].is_some())
        {
            self.child_gone(now, room_id, slot, disassoc_origin::CHILD);
        }
        let (bss, started, entry, awaiting) = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            room.pending.retain(|p| p.child_slot != slot);
            (room.bss_epoch, room.started, room.entry_open, room.awaiting_parent_start)
        };
        if awaiting {
            self.assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::NO_PARENT);
            return;
        }
        if a.bss_epoch < bss {
            self.assoc_fail(now, room_id, slot, a.req_id, bss, assoc_result::STALE);
            return;
        }
        let room = self.rooms.get_mut(&room_id).unwrap();
        room.pending.push(PendingAssoc {
            child_slot: slot,
            req: a.clone(),
            assoc_epoch: 0,
            deadline_us: now + self.cfg.t_connect_us,
            forwarded: false,
        });
        if started && entry && a.bss_epoch == bss && room.parent_sid().is_some() {
            self.release_pending(now, room_id);
        } else {
            self.counters.assoc_held += 1;
        }
    }

    /// Forward held ASSOC_REQs whose epoch is now the parent's, with entry open.
    fn release_pending(&mut self, now: u64, room_id: u32) {
        let mut fwd: Vec<(u64, AssocReq)> = Vec::new();
        {
            let Some(room) = self.rooms.get_mut(&room_id) else {
                return;
            };
            let Some(parent) = room.parent_sid() else {
                return;
            };
            if !room.started || !room.entry_open {
                return;
            }
            if self.cfg.assoc_batch > 0 {
                let ready = room
                    .pending
                    .iter()
                    .filter(|p| !p.forwarded && p.req.bss_epoch == room.bss_epoch)
                    .count();
                let associated = room.assoc.iter().filter(|a| a.is_some()).count();
                if associated == 0 && ready < self.cfg.assoc_batch {
                    return;
                }
                room.pending.sort_by_key(|p| p.child_slot);
            }
            let bss = room.bss_epoch;
            let mut next = room.next_assoc_epoch;
            for p in room.pending.iter_mut() {
                if !p.forwarded && p.req.bss_epoch == bss {
                    p.forwarded = true;
                    p.assoc_epoch = next;
                    next += 1;
                    let mut r = p.req.clone();
                    r.child_slot = p.child_slot;
                    r.assoc_epoch = p.assoc_epoch;
                    fwd.push((parent, r));
                }
            }
            room.next_assoc_epoch = next;
        }
        for (p, r) in fwd {
            self.queue_r(now, p, Record::AssocReq(r), 0, true, now);
        }
    }

    fn on_assoc_resp(&mut self, now: u64, psid: u64, room_id: u32, a: AssocResp) {
        let found = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let pos = room.pending.iter().position(|p| {
                p.forwarded
                    && p.child_slot == a.child_slot
                    && p.req.req_id == a.req_id
                    && p.assoc_epoch == a.assoc_epoch
            });
            pos.map(|i| room.pending.remove(i))
        };
        let Some(_p) = found else {
            self.counters.stale_epoch_drops += 1;
            self.disassoc_unclaimed_ok(now, psid, room_id, &a);
            return;
        };
        let (bss, csid) = {
            let room = &self.rooms[&room_id];
            (room.bss_epoch, room.slot_session[a.child_slot as usize])
        };
        if a.bss_epoch != bss {
            self.counters.stale_epoch_drops += 1;
            self.assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::STALE);
            return;
        }
        if a.result == assoc_result::OK {
            self.spect_assoc(room_id, a.bss_epoch, a.aid, _p.req.mac, _p.req.ssid);
        }
        if csid.is_none() && self.party_is_virtual(room_id, a.child_slot) {
            self.party_assoc_resp(now, psid, room_id, a);
            return;
        }
        if a.result == assoc_result::OK {
            let ok = {
                let room = &self.rooms[&room_id];
                a.aid >= 1 && room.assoc[a.aid as usize].is_none() && csid.is_some()
            };
            if !ok {
                self.violation(now, psid, "ASSOC_RESP aid invalid or in use");
                self.assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::REFUSED);
                self.disassoc_unclaimed_ok(now, psid, room_id, &a);
                return;
            }
            {
                let room = self.rooms.get_mut(&room_id).unwrap();
                room.assoc[a.aid as usize] = Some(Assoc {
                    slot: a.child_slot,
                    assoc_epoch: a.assoc_epoch,
                    rounds_out: 0,
                    replies_in: 0,
                    last_round_out: 0,
                    last_reply_round: 0,
                    statue: false,
                });
                room.slot_aid[a.child_slot as usize] = Some(a.aid);
            }
            self.counters.assoc_ok += 1;
            let c = csid.unwrap();
            self.queue_r(now, c, Record::AssocResp(a.clone()), 0, true, now);
            // late join into a running DataSharing session
            self.ds_late_join(now, room_id, a.aid, c);
        } else {
            self.counters.assoc_fail += 1;
            if let Some(c) = csid {
                self.queue_r(now, c, Record::AssocResp(a), 0, true, now);
            }
        }
    }

    /// An OK ASSOC_RESP that the relay does not apply -- its request expired
    /// after T_connect, the child cancelled it or left meanwhile -- was already
    /// applied by the parent (CONNECTED, child_bitmap) before it was sent, so
    /// the parent would keep a child that never becomes ready and wait T_gate
    /// for it every round. It is told the association is gone, as if the
    /// child had left (M3a verifier, fix round 2). Nothing is sent for a
    /// response that matches an association in place (a duplicate) or an
    /// older BSS epoch (the parent has reset its table since).
    fn disassoc_unclaimed_ok(&mut self, now: u64, psid: u64, room_id: u32, a: &AssocResp) {
        if a.result != assoc_result::OK || a.aid < 1 || a.aid > MAX_AID {
            return;
        }
        let (bss, in_place) = {
            let Some(room) = self.rooms.get(&room_id) else {
                return;
            };
            (
                room.bss_epoch,
                room.assoc[a.aid as usize]
                    .as_ref()
                    .map_or(false, |x| x.assoc_epoch == a.assoc_epoch),
            )
        };
        if in_place || a.bss_epoch != bss {
            return;
        }
        self.counters.assoc_resp_unclaimed += 1;
        self.queue_r(
            now,
            psid,
            Record::Disassoc(Disassoc {
                bss_epoch: a.bss_epoch,
                assoc_epoch: a.assoc_epoch,
                aid: a.aid,
                origin: disassoc_origin::RELAY_TIMEOUT,
                reason: 3,
                child_slot: a.child_slot,
            }),
            0,
            true,
            now,
        );
    }

    fn on_parent_disassoc(&mut self, now: u64, psid: u64, room_id: u32, d: Disassoc) {
        let ok = {
            let room = &self.rooms[&room_id];
            d.bss_epoch == room.bss_epoch
                && room.assoc[d.aid as usize]
                    .as_ref()
                    .map_or(false, |a| d.assoc_epoch == 0 || a.assoc_epoch == d.assoc_epoch)
        };
        if !ok || d.aid == 0 {
            self.counters.stale_epoch_drops += 1;
            let _ = psid;
            return;
        }
        let (slot, ae) = {
            let a = self.rooms[&room_id].assoc[d.aid as usize].as_ref().unwrap();
            (a.slot, a.assoc_epoch)
        };
        let mut fwd = d.clone();
        fwd.assoc_epoch = ae;
        fwd.child_slot = slot;
        fwd.origin = disassoc_origin::PARENT;
        self.spect_aid_left(room_id, d.aid, disassoc_origin::PARENT);
        self.cleanup_assoc(now, room_id, d.aid, Some(fwd.clone()));
        if self.party_is_virtual(room_id, slot) {
            self.party_parent_disassoc(now, room_id, slot, &fwd);
        }
    }

    fn on_child_disassoc(&mut self, now: u64, room_id: u32, slot: u8, d: Disassoc) {
        let ok = {
            let room = &self.rooms[&room_id];
            match room.slot_aid[slot as usize] {
                Some(aid) => {
                    let a = room.assoc[aid as usize].as_ref().unwrap();
                    (d.assoc_epoch == 0 || d.assoc_epoch == a.assoc_epoch) && (d.aid == aid || d.aid == 0)
                }
                None => false,
            }
        };
        // a child cancelling a pending request -- unless the DISASSOC names an
        // older association (records carrying an old epoch are dropped): a
        // child leaving a stale OK ASSOC_RESP must not cancel the request it
        // has pending meanwhile (M3a fix round 2)
        if ok || d.assoc_epoch == 0 {
            if let Some(room) = self.rooms.get_mut(&room_id) {
                room.pending.retain(|p| p.child_slot != slot);
            }
        }
        if !ok {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        self.child_gone(now, room_id, slot, disassoc_origin::CHILD);
    }

    fn on_round(&mut self, now: u64, psid: u64, room_id: u32, r: WmRound) {
        self.counters.rounds_rx += 1;
        let (bss, started, pmax) = {
            let room = &self.rooms[&room_id];
            (room.bss_epoch, room.started, room.parent_max)
        };
        if r.bss_epoch != bss || !started {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        if r.assoc_epoch != 0 {
            self.violation(now, psid, "WM_ROUND assoc_epoch from parent");
            return;
        }
        let total: usize = r.pkts.iter().map(|p| p.data.len()).sum();
        if pmax != 0 && total > pmax as usize {
            self.violation(now, psid, "WM_ROUND larger than parent_max");
            return;
        }
        self.spect_round(room_id, &r);
        // V3-HOSTMIG F2: the header a host statue's rounds continue from
        if let Some(room) = self.rooms.get_mut(&room_id).filter(|r| r.hostmig) {
            room.hs_last_round = Some((r.round, r.flags));
        }
        let mut ghosts: Vec<(u8, u32)> = Vec::new();
        let mut virt: Vec<(u8, u32, u8)> = Vec::new();
        let targets: Vec<(u8, u32, u64)> = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let mut t: Vec<(u8, u32, u64)> = Vec::new();
            for aid in 1..=MAX_AID {
                let Some(a) = room.assoc[aid as usize].as_mut() else {
                    continue;
                };
                if a.statue {
                    // K1: answered below by the relay
                    a.rounds_out += 1;
                    a.replies_in += 1;
                    a.last_round_out = a.last_round_out.max(r.round);
                    a.last_reply_round = r.round;
                    ghosts.push((aid, a.assoc_epoch));
                    continue;
                }
                let Some(s) = room.slot_session[a.slot as usize] else {
                    // V22: a virtual station answers below (vstation)
                    virt.push((aid, a.assoc_epoch, a.slot));
                    continue;
                };
                // counted so that a child can never reply more often than
                // it was polled (see on_reply)
                a.rounds_out += 1;
                a.last_round_out = a.last_round_out.max(r.round);
                t.push((aid, a.assoc_epoch, s));
            }
            t
        };
        // K1: a statue answers every round at once with an empty reply (the
        // ARM7 auto-reply with nothing queued), so the host's layer A keeps
        // it associated (MP lifetime) and its rounds are not held
        for (aid, ae) in ghosts {
            self.counters.k1_ghost_replies += 1;
            let tag = ((aid as u64) << 32) | ae as u64;
            self.queue_r(
                now,
                psid,
                Record::WmReply(WmReply {
                    bss_epoch: r.bss_epoch,
                    assoc_epoch: ae,
                    round: r.round,
                    aid,
                    pkts: Vec::new(),
                }),
                tag,
                false,
                now,
            );
        }
        if !virt.is_empty() {
            self.party_round(now, psid, room_id, &r, &virt);
        }
        for (aid, ae, csid) in targets {
            let pkts: Vec<WmPacket> = r
                .pkts
                .iter()
                .filter(|p| p.dest & (1u16 << aid) != 0)
                .cloned()
                .collect();
            let rec = Record::WmRound(WmRound {
                bss_epoch: r.bss_epoch,
                assoc_epoch: ae,
                round: r.round,
                flags: r.flags,
                pkts,
            });
            self.counters.rounds_fanout += 1;
            self.queue_r(now, csid, rec, ae as u64, false, now);
        }
    }

    fn on_reply(&mut self, now: u64, csid: u64, room_id: u32, slot: u8, r: WmReply) {
        let (ok, parent, cmax, outstanding, last_reply, last_out) = {
            let room = &self.rooms[&room_id];
            let a = room.assoc[(r.aid as usize).min(MAX_AID as usize)].as_ref();
            let ok = r.aid >= 1
                && r.aid <= MAX_AID
                && room.started
                && r.bss_epoch == room.bss_epoch
                && room.slot_aid[slot as usize] == Some(r.aid)
                && a.map_or(false, |a| a.assoc_epoch == r.assoc_epoch);
            let outstanding = a.map_or(0, |a| a.rounds_out.saturating_sub(a.replies_in));
            (
                ok,
                room.parent_sid(),
                room.child_max,
                outstanding,
                a.map_or(0, |a| a.last_reply_round),
                a.map_or(0, |a| a.last_round_out),
            )
        };
        if !ok {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        let total: usize = r.pkts.iter().map(|p| p.data.len()).sum();
        if cmax != 0 && total > cmax as usize + 2 {
            self.violation(now, csid, "WM_REPLY larger than child_max+2");
            return;
        }
        // a child answers each round once (ARM7 auto-reply): a reply with
        // no round outstanding is the child's fault and is not forwarded,
        // so it can never fill the parent's R queue
        if outstanding == 0 {
            self.counters.replies_without_round += 1;
            self.violation(now, csid, "WM_REPLY without an outstanding round");
            return;
        }
        // M3b: one reply per round, in round order, to a round it was sent,
        // within the reply window (bounds what a child can make the
        // parent's link carry: REPLY_WINDOW)
        if r.round <= last_reply || r.round > last_out {
            self.counters.replies_out_of_order += 1;
            self.violation(now, csid, "WM_REPLY round out of order");
            return;
        }
        if last_out.saturating_sub(r.round) >= REPLY_WINDOW {
            self.counters.replies_out_of_window += 1;
            self.violation(now, csid, "WM_REPLY older than the reply window");
            return;
        }
        if let Some(a) = self
            .rooms
            .get_mut(&room_id)
            .and_then(|room| room.assoc[r.aid as usize].as_mut())
        {
            a.replies_in += 1;
            a.last_reply_round = r.round;
        }
        self.spect_reply(room_id, r.bss_epoch, r.aid, &r.pkts);
        if let Some(p) = parent {
            let tag = ((r.aid as u64) << 32) | r.assoc_epoch as u64;
            self.counters.replies_fwd += 1;
            self.queue_r(now, p, Record::WmReply(r), tag, false, now);
        } else if self.rooms.get(&room_id).map_or(false, |r| r.hs.is_some()) {
            // V3-HOSTMIG F2: an answer to a synthetic round
            self.counters.hostmig.phantom_replies += 1;
        }
    }

    // ---------------------------------------------------------- DataSharing

    fn choose_l(&mut self, now: u64, room_id: u32, members: &[(u8, u64)]) -> (u32, String) {
        // L9: while the session history is short, the M5 history leaves
        // isolated spikes out too
        let spike = self.cfg.l_spike_filter && self.sess_short(now, room_id, members);
        let (l0, why0) = self.choose_l_m5_open(now, room_id, members, spike);
        let LPolicy::Auto { min, max, .. } = self.l_policy_for(room_id) else {
            return (l0, why0);
        };
        if !self.cfg.l_session {
            let why = format!("legacy (--l-policy legacy): {}", why0);
            self.counters.auto_l_why = why.clone();
            return (l0, why);
        }
        // M8 close-out ruling 2 (F3): re-chosen at every DS_OPEN from the
        // lobby room's whole session (lobby + every earlier match), never
        // below the M5 rule on the last 60 s, never above max (<= L_MAX)
        let mut left_out = String::new();
        let (l, why) = match self.session_rule_n(now, room_id, members, min, max) {
            Some((ls, whys, note)) => {
                left_out = note;
                let l = l0.max(ls).clamp(min, max);
                (
                    l,
                    format!("session policy: L={} = max(session {}, M5 rule {}) | session: {} | M5: {}", l, ls, l0, whys, why0),
                )
            }
            None => (l0, format!("session policy: L={} (no session history yet: M5 rule) | M5: {}", l0, why0)),
        };
        // U3I-7 (ruling 53 (3)): the first game of a lobby room has only the
        // in-game lobby's few seconds of history: one step safer when the
        // rule already asks for more than the native L (a calm LAN stays 2)
        let first = self
            .rooms
            .get(&room_id)
            .and_then(|r| self.sess_hist.get(&r.name))
            .map_or(true, |h| h.ds_opens == 0);
        let max = max.min(dsseq::L_MAX);
        let (l, why) = if first && self.cfg.l_first_step > 0 && l > dsseq::L_MIN && l < max {
            if self.first_steady(now, room_id, members) {
                (l, format!("first game, steady links: L={} | {}", l, why))
            } else {
                let l2 = (l + self.cfg.l_first_step).min(max);
                (l2, format!("first game +{}: L={} | {}", l2 - l, l2, why))
            }
        } else {
            (l, why)
        };
        // L9: first, so the event log's cut (WHY_MAX) keeps it
        let why = if left_out.is_empty() { why } else { format!("isolated spikes left out ({}) | {}", left_out, why) };
        // LCAP-KURAL (`--l-normal on`; off: unchanged)
        let (l, why) = self.l_normal(now, room_id, members, l, why, min, max);
        self.counters.auto_l_last = l;
        self.counters.auto_l_why = why.clone();
        (l, why)
    }

    /// R-1b: [`Relay::choose_l_m5`] at most once per room per
    /// `cfg.l_open_min_us` ([`L_OPEN_MIN_US`]) with an automatic policy; a
    /// DS_OPEN inside the interval reuses the room's previous choice.
    fn choose_l_m5_open(&mut self, now: u64, room_id: u32, members: &[(u8, u64)], spike: bool) -> (u32, String) {
        if !matches!(self.cfg.l_policy, LPolicy::Auto { .. }) {
            return self.choose_l_m5(now, room_id, members, spike);
        }
        if let Some((at, l, why)) = self.rooms.get(&room_id).and_then(|r| r.l_open_last.clone()) {
            let age = now.saturating_sub(at);
            // EQ-1: a changed member list shortens the reuse interval
            let same = self.rooms.get(&room_id).map_or(false, |r| r.l_open_members.as_slice() == members);
            let reuse_us = if same { self.cfg.l_open_min_us } else { self.cfg.l_open_min_us.min(L_OPEN_CHANGED_MIN_US) };
            if age < reuse_us {
                let why = format!(
                    "auto (DS_OPEN {:.1} s after this room's previous choice, reused: one per {} s, R-1b): {}",
                    age as f64 / 1e6,
                    self.cfg.l_open_min_us / 1_000_000,
                    why
                );
                self.counters.auto_l_last = l;
                self.counters.auto_l_why = why.clone();
                return (l, why);
            }
        }
        let (l, why) = self.choose_l_m5(now, room_id, members, spike);
        if let Some(r) = self.rooms.get_mut(&room_id) {
            r.l_open_last = Some((now, l, why.clone()));
            r.l_open_members = members.to_vec();
        }
        (l, why)
    }

    /// The M5 automatic rule (replay of the last 60 s), or the fixed L.
    /// `spike` (L9, a short session history): the history leaves isolated
    /// spikes out, and a background result (computed without that) is used
    /// only when no member's history has one.
    fn choose_l_m5(&mut self, now: u64, room_id: u32, members: &[(u8, u64)], spike: bool) -> (u32, String) {
        match self.l_policy_for(room_id) {
            LPolicy::Fixed(l) => (l.clamp(1, 16), format!("fixed --l {}", l)),
            LPolicy::Auto { min, max, history_s } => {
                // a recent result from the background worker (computed on
                // the same lobby history of every room member) avoids
                // blocking the relay
                let full = self.rooms.get(&room_id).map_or(false, |r| r.cached_l_full);
                // M5 fix round: only for the same member list (a station
                // that joined after the job, or one between relay sessions
                // then, would be left out)
                let same = self
                    .rooms
                    .get(&room_id)
                    .map_or(false, |r| r.cached_l_members.as_slice() == members);
                let mut fresh = None;
                if let Some((l, at)) = self.rooms.get(&room_id).and_then(|r| r.cached_l) {
                    if !same && full {
                        self.counters.auto_l_cache_member_miss += 1;
                    }
                    let f = (full && same && now.saturating_sub(at) <= 30_000_000)
                        .then(|| self.l_input(room_id, members, history_s, spike));
                    if let Some(fresh) = f.as_ref().filter(|f| f.spikes.is_empty()) {
                        self.counters.auto_l_cached += 1;
                        self.counters.auto_l_last = l;
                        let fm: Vec<String> = fresh
                            .members
                            .iter()
                            .map(|(sl, all, used, span)| format!("slot{}:{}/{}@{:.1}s", sl, used, all, span))
                            .collect();
                        let why = format!(
                            "auto (background result {:.1} s old): {} | history now [{}]",
                            now.saturating_sub(at) as f64 / 1e6,
                            self.rooms[&room_id].cached_l_why,
                            fm.join(" ")
                        );
                        self.counters.auto_l_why = why.clone();
                        return (l, why);
                    }
                    fresh = f;
                }
                let t0 = std::time::Instant::now();
                let input = fresh.unwrap_or_else(|| self.l_input(room_id, members, history_s, spike));
                let (l, why) = compute_l_explained_max(&input, min, max, self.cfg.l_replay_rows_max);
                self.counters.auto_l_runs += 1;
                self.counters.auto_l_last = l;
                self.counters.auto_l_ms_last = t0.elapsed().as_secs_f64() * 1000.0;
                let why = format!("auto (computed now): {}{}", why, spike_note(&input));
                self.counters.auto_l_why = why.clone();
                (l, why)
            }
        }
    }

    /// Every station of the room (all slot sessions, associated or not):
    /// the L choice uses the lobby history of every room member (PLAN
    /// §3.6), not only the stations associated at DS_OPEN -- in YB2P the
    /// children re-associate to the match BSS after the host's Start.
    ///
    /// M5 fix round: a slot between relay sessions (its runner re-INITs WM,
    /// one relay session per INITIALIZE) is a member too, with sid 0 and its
    /// parked history (`slot_hist`), when that history is recent
    /// (`PARKED_RECENT_US`).
    fn room_members_for_l(&self, room_id: u32) -> Vec<(u8, u64)> {
        let Some(r) = self.rooms.get(&room_id) else {
            return Vec::new();
        };
        let newest = (0..8usize)
            .filter_map(|slot| r.slot_hist[slot].iter().filter_map(|seg| seg.back()).map(|x| x.0).max())
            .chain(
                (0..8usize)
                    .filter_map(|slot| r.slot_session[slot])
                    .filter_map(|sid| self.sessions.get(&sid))
                    .filter_map(|s| s.hist.back().map(|x| x.0)),
            )
            .max()
            .unwrap_or(0);
        (0..8u8)
            .filter_map(|slot| match r.slot_session[slot as usize] {
                Some(sid) => Some((slot, sid)),
                None => {
                    let last = r.slot_hist[slot as usize].iter().filter_map(|seg| seg.back()).map(|x| x.0).max()?;
                    (newest.saturating_sub(last) <= PARKED_RECENT_US).then_some((slot, 0))
                }
            })
            .collect()
    }

    /// Jobs for the background L worker (`cfg.async_l`): every 10 s per room
    /// whose parent is in PARENT state and has no DataSharing session.
    pub fn take_l_jobs(&mut self, now: u64) -> Vec<LJob> {
        let LPolicy::Auto { min, max, history_s } = self.cfg.l_policy.clone() else {
            return Vec::new();
        };
        if !self.cfg.async_l {
            return Vec::new();
        }
        let mut jobs = Vec::new();
        let ids: Vec<u32> = self.rooms.keys().copied().collect();
        for id in ids {
            let members: Vec<(u8, u64)> = {
                let r = &self.rooms[&id];
                if !r.started || r.ds.is_some() || now < r.last_l_job + 10_000_000 {
                    continue;
                }
                if r.parent_sid().is_none() {
                    continue;
                }
                // R-1c: one job per room at a time (asked again at the next poll)
                if self.l_jobs_out.contains_key(&id) {
                    continue;
                }
                self.room_members_for_l(id)
            };
            // R1B-DOS-1 (3.5): the row budget is checked on an upper bound of the
            // input's rows BEFORE the input is built (a hostile room's up to 786 k
            // rows were built, then thrown away when the budget was full)
            let bound = self.l_rows_bound(id, &members);
            let out: usize = self.l_jobs_out.values().sum();
            if out > 0 && out.saturating_add(bound) > self.cfg.l_job_rows_max {
                if let Some(r) = self.rooms.get_mut(&id) {
                    r.last_l_job = now; // counts as asked: the next try in 10 s
                }
                continue;
            }
            let input = self.l_input(id, &members, history_s, false);
            let full = input.span_ok
                && !input.members.is_empty()
                && input.members.iter().all(|m| {
                    // NET-L EQ-3 (`--l-bg-cap on`): a history held at HIST_MAX
                    // entries (a host's ~51-56 s) counts as full too
                    m.3 >= 59.0 || (self.cfg.l_bg_cap && m.1 >= HIST_MAX && m.3 >= L_BG_CAP_MIN_SPAN_S)
                });
            // R-1c: the jobs out hold at most cfg.l_job_rows_max rows (any one job fits alone)
            let rows: usize = input.series.iter().map(|s| s.len()).sum();
            let out: usize = self.l_jobs_out.values().sum();
            let r = self.rooms.get_mut(&id).unwrap();
            r.last_l_job = now;
            if out > 0 && out.saturating_add(rows) > self.cfg.l_job_rows_max {
                continue;
            }
            r.last_job_full = (now, full);
            r.last_job_members = members;
            // v3.1 LCAP: the room's own ceiling
            let max = r.l_max.map_or(max, |l| max.min(l).max(min));
            self.l_jobs_out.insert(id, rows);
            jobs.push(LJob {
                room: id,
                input,
                min,
                max,
                at_us: now,
                replay_rows_max: self.cfg.l_replay_rows_max,
            });
        }
        jobs
    }

    /// R1B-DOS-1: the most rows [`Relay::l_input`] can build for `members`:
    /// every history entry of each member plus its lost-datagram fill cap.
    /// Cheap (lengths only).
    fn l_rows_bound(&self, room_id: u32, members: &[(u8, u64)]) -> usize {
        let empty: VecDeque<(u64, u32, u32)> = VecDeque::new();
        let mut n = 0usize;
        for (slot_or_aid, sid) in members {
            let (prev, cur): (&[VecDeque<(u64, u32, u32)>], &VecDeque<(u64, u32, u32)>) = match self.sessions.get(sid) {
                Some(s) => (s.hist_prev.as_slice(), &s.hist),
                None => match self.rooms.get(&room_id) {
                    Some(r) if (*slot_or_aid as usize) < 8 && !r.slot_hist[*slot_or_aid as usize].is_empty() => {
                        (r.slot_hist[*slot_or_aid as usize].as_slice(), &empty)
                    }
                    _ => continue,
                },
            };
            let entries = cur.len().saturating_add(prev.iter().map(|g| g.len()).fold(0usize, |a, b| a.saturating_add(b)));
            n = n.saturating_add(entries).saturating_add(self.cfg.l_fill_max as usize);
        }
        n
    }

    /// Result from the background L worker.
    pub fn set_l_result(&mut self, room: u32, l: u32, at_us: u64, ms: f64) {
        self.set_l_result_why(room, l, at_us, ms, String::new());
    }

    /// [`Relay::set_l_result`] with the explanation of the choice (M5 log).
    pub fn set_l_result_why(&mut self, room: u32, l: u32, at_us: u64, ms: f64, why: String) {
        // R-1c: the room's job is answered (also when the room has closed since)
        self.l_jobs_out.remove(&room);
        if let Some(r) = self.rooms.get_mut(&room) {
            r.cached_l_why = why;
            r.cached_l_full = r.last_job_full.0 == at_us && r.last_job_full.1;
            r.cached_l_members = if r.last_job_full.0 == at_us {
                r.last_job_members.clone()
            } else {
                Vec::new()
            };
            r.cached_l = Some((l, at_us));
            self.counters.auto_l_runs += 1;
            self.counters.auto_l_ms_last = ms;
        }
    }

    /// Each member's lobby history as a one-way series (RTT/2 per datagram;
    /// datagrams missing from the seq stream = lost). `spike` (L9, a short
    /// session history): a member whose highest per-second RTT is an
    /// isolated spike ([`spike_clip_us`]) has every RTT above the maximum
    /// outside that moment clipped to it (`LInput::spikes`).
    fn l_input(&self, room_id: u32, members: &[(u8, u64)], history_s: f64, spike: bool) -> LInput {
        let mut series: Vec<Vec<(f64, Option<f64>)>> = Vec::new();
        let mut all_rtt: Vec<f64> = Vec::new();
        let mut span_ok = true;
        let mut mem_info: Vec<(u8, usize, usize, f64)> = Vec::new();
        let mut spikes: Vec<(u8, u32, u32, u32)> = Vec::new();
        let empty: VecDeque<(u64, u32, u32)> = VecDeque::new();
        for (slot_or_aid, sid) in members {
            // a live session: its earlier sessions' history, then its own;
            // a slot between sessions (M5 fix round): its parked history
            let (prev, cur): (&[VecDeque<(u64, u32, u32)>], &VecDeque<(u64, u32, u32)>) =
                match self.sessions.get(sid) {
                    Some(s) => (s.hist_prev.as_slice(), &s.hist),
                    None => match self.rooms.get(&room_id) {
                        Some(r) if (*slot_or_aid as usize) < 8 && !r.slot_hist[*slot_or_aid as usize].is_empty() => {
                            (r.slot_hist[*slot_or_aid as usize].as_slice(), &empty)
                        }
                        _ => continue,
                    },
                };
            let Some(last) = cur.back().or_else(|| prev.last().and_then(|g| g.back())) else {
                span_ok = false;
                continue;
            };
            let from = last.0.saturating_sub((history_s * 1e6) as u64);
            // segments: the slot's earlier sessions, then this one; seq gaps
            // (losses) only within a segment
            let mut segs: Vec<Vec<&(u64, u32, u32)>> = Vec::new();
            for seg in prev.iter().chain(std::iter::once(cur)) {
                let v: Vec<&(u64, u32, u32)> = seg.iter().filter(|x| x.0 >= from && x.2 > 0).collect();
                if !v.is_empty() {
                    segs.push(v);
                }
            }
            let first_t = segs.first().and_then(|v| v.first()).map(|x| x.0);
            let last_t = segs.last().and_then(|v| v.last()).map(|x| x.0);
            let nsamp: usize = segs.iter().map(|v| v.len()).sum();
            let nall: usize = cur.len() + prev.iter().map(|g| g.len()).sum::<usize>();
            mem_info.push((
                *slot_or_aid,
                nall,
                nsamp,
                last_t.unwrap_or(0).saturating_sub(first_t.unwrap_or(0)) as f64 / 1e6,
            ));
            if nsamp < 2 || last_t.unwrap_or(0).saturating_sub(first_t.unwrap_or(0)) < 5_000_000 {
                span_ok = false;
            }
            // L9: a short history clips an isolated spike to the member's
            // maximum outside it
            let clip = if spike { spike_clip_us(segs.iter().flatten().map(|x| (x.0, x.2))) } else { None };
            if let Some((top, c)) = clip {
                let n = segs.iter().flatten().filter(|x| x.2 > c).count() as u32;
                spikes.push((*slot_or_aid, top, c, n));
            }
            let rtt = |x: &(u64, u32, u32)| clip.map_or(x.2, |(_, c)| x.2.min(c));
            let mut rows = Vec::new();
            // R-1: lost-datagram rows this member may still add
            let mut fill_left = self.cfg.l_fill_max;
            for h in &segs {
                for w in h.windows(2) {
                    let (a, b) = (w[0], w[1]);
                    let ow = rtt(a) as f64 / 2000.0;
                    let ta = a.0 as f64 / 1000.0 - ow;
                    rows.push((ta, Some(ow)));
                    all_rtt.push(rtt(a) as f64 / 1000.0);
                    let gap = b.1.saturating_sub(a.1);
                    if gap > 1 && gap < 100_000 && gap - 1 <= fill_left {
                        fill_left -= gap - 1;
                        let tb = b.0 as f64 / 1000.0 - rtt(b) as f64 / 2000.0;
                        for k in 1..gap {
                            let t = ta + (tb - ta) * k as f64 / gap as f64;
                            rows.push((t, None));
                        }
                    }
                }
                if let Some(x) = h.last() {
                    rows.push((x.0 as f64 / 1000.0 - rtt(x) as f64 / 2000.0, Some(rtt(x) as f64 / 2000.0)));
                }
            }
            if !rows.is_empty() {
                let t0 = rows[0].0;
                for r in rows.iter_mut() {
                    r.0 -= t0;
                }
                series.push(rows);
            }
        }
        LInput {
            series,
            all_rtt,
            span_ok,
            members: mem_info,
            spikes,
        }
    }

    fn on_ds_open_parent(&mut self, now: u64, psid: u64, room_id: u32, d: DsOpen) {
        let (bss, last) = {
            let room = &self.rooms[&room_id];
            (room.bss_epoch, room.last_ds_epoch)
        };
        if d.aid != 0 || d.bss_epoch != bss {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        if d.ds_epoch <= last {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        if self.rooms[&room_id].ds.is_some() {
            self.ds_close(now, room_id, ds_close_reason::SUPERSEDED);
        }
        let bitmap = d.aid_bitmap | 1;
        // members: parent + associated children in the bitmap
        let mut members: Vec<(u8, u64)> = vec![(0, psid)];
        {
            let room = &self.rooms[&room_id];
            for aid in 1..=MAX_AID {
                if bitmap & (1 << aid) == 0 {
                    continue;
                }
                if let Some(a) = room.assoc[aid as usize].as_ref() {
                    if a.statue {
                        continue;
                    }
                    if let Some(s) = room.slot_session[a.slot as usize] {
                        members.push((aid, s));
                    }
                }
            }
        }
        // K1: a statue of this BSS is a member of the new session too (the
        // host's game still counts it): its records come from the sequencer
        let statue_aids: Vec<u8> = {
            let room = &self.rooms[&room_id];
            (1..=MAX_AID)
                .filter(|a| bitmap & (1 << a) != 0)
                .filter(|a| room.assoc[*a as usize].as_ref().map_or(false, |x| x.statue))
                .collect()
        };
        // V22: virtual stations associated now, members driven by their owners
        let party_aids = self.party_ds_open_members(room_id, bitmap);
        let lm = self.room_members_for_l(room_id);
        let (l, why) = self.choose_l(now, room_id, &lm);
        if let Some(name) = self.rooms.get(&room_id).map(|r| r.name.clone()) {
            if let Some(h) = self.sess_hist.get_mut(&name) {
                h.ds_opens += 1;
            }
        }
        if self.cfg.rtt_trace && self.rtt_trace.len() < RTT_TRACE_BUF_MAX {
            self.rtt_trace.push(RttTraceRec {
                t_us: now,
                room: room_id,
                slot: 255,
                seq: l,
                rtt_us: 0,
                in_ds: true,
            });
        }
        let mut aids: Vec<u8> = members.iter().map(|m| m.0).collect();
        aids.extend(statue_aids.iter().copied());
        aids.extend(party_aids.iter().copied());
        eprintln!(
            "[relay] room {} DataSharing open: ds_epoch {} port {} aidBitmap {:#06x} dataLength {} \
             kids_at_open {} L={} [{}]; sequencer members at open (aids) {:?}, later associations join with lag L",
            room_id, d.ds_epoch, d.port, bitmap, d.data_len, d.flags & ds_open_flags::KIDS_AT_OPEN, l, why, aids
        );
        if self.cfg.evlog {
            // n: DataSharing opens of this lobby room so far (2+ = a
            // rematch or a later game); n_rr: in this relay room
            let n = self
                .rooms
                .get(&room_id)
                .and_then(|r| self.sess_hist.get(&r.name))
                .map(|h| h.ds_opens);
            let n_rr = self.evlog.match_open(room_id);
            self.ev(
                now,
                room_id,
                "ds_open",
                vec![
                    ("ds", d.ds_epoch.into()),
                    ("n", n.into()),
                    ("n_rr", n_rr.into()),
                    ("l", l.into()),
                    ("why", crate::evlog::cut_chars(&why, crate::evlog::WHY_MAX).into()),
                    ("aids", aids.clone().into()),
                    ("statues", statue_aids.clone().into()),
                ],
            );
        }
        let (mut seq, mut start) = Sequencer::open(l, bitmap, d.data_len as usize, &aids, self.cfg.strict);
        for a in &statue_aids {
            match seq.set_statue(*a) {
                Ok(more) => start.extend(more),
                Err(e) => {
                    self.counters.k1_fallback_native += 1;
                    seq.leave(*a);
                    if self.cfg.evlog {
                        let err = crate::evlog::cut_chars(&format!("{:?}", e), 60);
                        let slot = self.rooms[&room_id].assoc[*a as usize].as_ref().map(|x| x.slot);
                        self.ev(now, room_id, "k1_fallback", vec![("slot", slot.into()), ("aid", (*a).into()), ("err", err.into())]);
                    }
                }
            }
        }
        let mut ds = RoomDs {
            epoch: d.ds_epoch,
            seq,
            port: d.port,
            data_len: d.data_len,
            aid_bitmap: bitmap,
            flags: d.flags & ds_open_flags::KNOWN,
            ring: VecDeque::new(),
            comp_t: VecDeque::new(),
            lr_since: now + LR_SETTLE_OPEN_US,
            lr_last_eval: now,
            lr_pending: None,
            tick: ladapt::DsTick::new(now, l),
            slow: (self.cfg.evlog || self.cfg.slow_mark || self.cfg.match_summary)
                .then(|| Box::new(slowlog::DsSlow::new(now))),
            mark: self
                .cfg
                .slow_mark
                .then(|| Box::new(slowmark::MarkTracker::with_subst(self.cfg.slow_mark_subst.0, self.cfg.slow_mark_subst.1))),
            late: latefill::RoomLate::default(),
            lcap: self.cfg.match_summary.then(Box::default),
            spect: self.spect_pending_for(room_id),
        };
        if self.cfg.late_fill {
            ds.seq.enable_late(self.cfg.late_stale);
        }
        for set in start {
            push_ring(&mut ds, &set, now);
        }
        {
            let room = self.rooms.get_mut(&room_id).unwrap();
            room.ds = Some(ds);
            room.last_ds_epoch = d.ds_epoch;
        }
        self.spect_ds_open(now, room_id, &d, bitmap, l);
        for set in self.party_ds_opened(room_id, &party_aids) {
            if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
                push_ring(ds, &set, now);
            }
        }
        self.counters.ds_opened += 1;
        self.counters.ds_sets_composed += l as u64;
        self.log(|| format!("room {} DS open epoch {} L={} members {:?}", room_id, d.ds_epoch, l, aids));
        for (aid, sid) in members {
            self.ds_notify_member(now, room_id, aid, sid, 0, l as u64, &d, l);
        }
    }

    #[allow(clippy::too_many_arguments)]
    fn ds_notify_member(&mut self, now: u64, room_id: u32, aid: u8, sid: u64, k: u64, j: u64, d: &DsOpen, l: u32) {
        let bss = self.rooms[&room_id].bss_epoch;
        let rec = Record::DsOpen(DsOpen {
            ds_epoch: d.ds_epoch,
            bss_epoch: bss,
            port: d.port,
            aid,
            aid_bitmap: d.aid_bitmap | 1,
            data_len: d.data_len,
            l: l as u8,
            flags: d.flags & ds_open_flags::KNOWN,
            k: k as u32,
            j: j as u32,
        });
        if let Some(s) = self.sessions.get_mut(&sid) {
            s.ds = Some(SessDs {
                epoch: d.ds_epoch,
                aid,
                k,
                tx: BTreeMap::new(),
                ack_next: k,
                ack_sack: 0,
                input_ack_dirty: true,
                input_ack_since: now,
                last_echo_sent: 0,
                last_ack_rx: 0,
                started: aid == 0,
                scan_needed: true,
                next_scan_us: 0,
                gap_kick: false,
                last_set_tx_us: 0,
                ack_moved_us: now,
            });
        }
        self.queue_r(now, sid, rec, 0, true, now);
    }

    fn ds_late_join(&mut self, now: u64, room_id: u32, aid: u8, csid: u64) {
        let res = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let Some(ds) = room.ds.as_mut() else {
                return;
            };
            if ds.aid_bitmap & (1 << aid) == 0 || ds.seq.is_halted() {
                return;
            }
            match ds.seq.join(aid) {
                Ok((k, j)) => Some((k, j, ds.epoch, ds.port, ds.aid_bitmap, ds.data_len, ds.seq.l, ds.flags)),
                Err(_) => None,
            }
        };
        if let Some((k, j, epoch, port, bm, dl, l, flags)) = res {
            self.counters.ds_late_joins += 1;
            self.spect_join(room_id, aid, k);
            if let Some(slot) = self.sessions.get(&csid).map(|s| s.slot) {
                self.party_ds_join_owner(room_id, aid, slot);
            }
            let d = DsOpen {
                ds_epoch: epoch,
                bss_epoch: 0,
                port,
                aid: 0,
                aid_bitmap: bm,
                data_len: dl,
                l: l as u8,
                flags,
                k: 0,
                j: 0,
            };
            self.ds_notify_member(now, room_id, aid, csid, k, j, &d, l);
        }
    }

    fn on_ds_open_child(&mut self, now: u64, sid: u64, room_id: u32, d: DsOpen) {
        let (epoch, port, dl) = match self.rooms.get(&room_id).and_then(|r| r.ds.as_ref()) {
            Some(ds) => (ds.epoch, ds.port, ds.data_len),
            None => {
                self.counters.stale_epoch_drops += 1;
                return;
            }
        };
        let s = self.sessions.get_mut(&sid).unwrap();
        match s.ds.as_mut() {
            Some(sd) if (d.ds_epoch == 0 || d.ds_epoch == epoch) && d.aid == sd.aid => {
                if d.port != port || d.data_len != dl {
                    self.violation(now, sid, "DS_OPEN parameters differ from parent");
                    return;
                }
                sd.started = true;
            }
            _ => self.counters.stale_epoch_drops += 1,
        }
    }

    fn ds_close(&mut self, now: u64, room_id: u32, reason: u8) {
        // M6 fix: a graceful close (the parent's RESET/END, its own End)
        // carries the last composed set; a halt (member lost, invariant,
        // window overrun) or a superseded session does not -- nothing after
        // it is guaranteed, the children take the game's error path.
        let graceful = matches!(
            reason,
            ds_close_reason::RESET | ds_close_reason::PARENT_CLOSED | ds_close_reason::END
        );
        self.spect_ds_close(room_id, reason);
        let Some(mut ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.take()) else {
            return;
        };
        for r in ds.seq.rejoins() {
            // REJOIN-1 (`--rejoin on` only): a returning station's drive at the end of the session
            eprintln!("[relay] room {} REJOIN end of session {}: {}", room_id, ds.epoch, serde_json::to_string(r).unwrap_or_default());
        }
        // U3I-7: the session's last tick-ratio window and its summary
        self.ds_tick_close(now, room_id, &mut ds);
        // B15: the session's late-fill record
        if self.cfg.late_fill {
            self.lf_closed(now, room_id, &mut ds);
        }
        // v3.1 B10: the match summary for the lobby
        self.lcap_closed(room_id, &ds);
        let (epoch, sids, final_n) = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let final_n = if graceful { ds.seq.newest() } else { None };
            let epoch = ds.epoch;
            // keep the ring for the children's drains (replaces an older one)
            room.ds_drain = if final_n.is_some() { Some(ds) } else { None };
            (epoch, room.sessions(), final_n)
        };
        self.counters.ds_closed += 1;
        if final_n.is_some() {
            self.counters.ds_close_final += 1;
        }
        if self.cfg.evlog {
            let why = match reason {
                ds_close_reason::END => "end",
                ds_close_reason::PARENT_CLOSED => "parent_closed",
                ds_close_reason::HALTED => "halted",
                ds_close_reason::SUPERSEDED => "superseded",
                ds_close_reason::RESET => "reset",
                _ => "other",
            };
            self.ev(now, room_id, "ds_close", vec![("ds", epoch.into()), ("why", why.into()), ("final", final_n.into())]);
        }
        for sid in sids {
            let Some(s) = self.sessions.get_mut(&sid) else {
                continue;
            };
            let sd = match s.ds.take() {
                Some(sd) if sd.epoch == epoch => sd,
                _ => continue,
            };
            let aid = sd.aid;
            if let Some(f) = final_n {
                if s.role == role::CHILD && sd.ack_next.max(sd.k) <= f {
                    let mut sd = sd;
                    sd.scan_needed = true;
                    s.ds_drain = Some(DsDrain {
                        sd,
                        final_n: f,
                        until: now + DS_DRAIN_US,
                    });
                    self.counters.ds_drains += 1;
                }
            }
            self.queue_r(
                now,
                sid,
                Record::DsClose(DsClose {
                    ds_epoch: epoch,
                    aid,
                    reason,
                    final_n: final_n.map(|f| f as u32),
                }),
                0,
                true,
                now,
            );
        }
    }

    fn on_ds_input(&mut self, now: u64, sid: u64, d: DsInput) {
        self.counters.ds_inputs_rx += d.count as u64;
        let room_id = self.sessions[&sid].room;
        let (epoch, dl) = match self.rooms.get(&room_id).and_then(|r| r.ds.as_ref()) {
            Some(ds) => (ds.epoch, ds.data_len),
            None => {
                self.counters.stale_epoch_drops += 1;
                return;
            }
        };
        if d.ds_epoch != epoch {
            self.counters.stale_epoch_drops += 1;
            return;
        }
        let aid = match self.sessions[&sid].ds.as_ref() {
            Some(sd) if sd.epoch == epoch => sd.aid,
            _ => {
                self.counters.ds_input_errors += 1;
                return;
            }
        };
        if d.data_len != dl {
            self.violation(now, sid, "DS_INPUT data_len");
            return;
        }
        let items: Vec<&[u8]> = d.data.chunks(dl as usize).collect();
        let slot = self.sessions[&sid].slot;
        let (res, before, after, halted) = {
            let ds = self.rooms.get_mut(&room_id).unwrap().ds.as_mut().unwrap();
            let before = ds.seq.asserts.clone();
            if let Some(sl) = ds.slow.as_deref_mut() {
                sl.inputs(now, aid, slot, d.first_i as u64, items.len(), ds.seq.input_ack(aid).unwrap_or(0));
            }
            let res = ds.seq.add_inputs(aid, d.first_i as u64, &items);
            let after = ds.seq.asserts.clone();
            if let Ok(sets) = &res {
                if let Some(sl) = ds.slow.as_deref_mut() {
                    sl.composed(now, &ds.seq, sets);
                }
                for set in sets {
                    push_ring(ds, set, now);
                }
            }
            (res, before, after, ds.seq.is_halted())
        };
        self.take_done_events(room_id); // BOT-1: a newcomer's seat the parent now names (nothing unless --takeover)
        if after != before {
            self.counters.i1_asserts += after.i1 - before.i1;
            self.counters.i2_asserts += after.i2 - before.i2;
            self.counters.i3_asserts += after.i3 - before.i3;
            eprintln!(
                "[relay] room {} DataSharing invariant violation (aid {}): {:?}",
                room_id, aid, after
            );
            if self.cfg.evlog {
                let f = vec![
                    ("aid", aid.into()),
                    ("i1", (after.i1 - before.i1).into()),
                    ("i2", (after.i2 - before.i2).into()),
                    ("i3", (after.i3 - before.i3).into()),
                ];
                self.ev(now, room_id, "ds_violation", f);
            }
        }
        match res {
            Ok(sets) => {
                self.counters.ds_sets_composed += sets.len() as u64;
                if !sets.is_empty() {
                    let sids = self.rooms[&room_id].sessions();
                    for x in sids {
                        if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                            sd.scan_needed = true;
                        }
                    }
                }
            }
            Err(dsseq::SeqError::OutOfWindow) => self.counters.ds_input_errors += 1,
            Err(dsseq::SeqError::Halted) => {}
            Err(_) => {
                self.counters.ds_input_errors += 1;
                self.violation(now, sid, "DS_INPUT rejected by sequencer");
            }
        }
        if !halted {
            self.ds_l_raise(now, room_id);
        }
        // B15: the deadline clocks of the open sets
        if self.cfg.late_fill && !halted {
            self.lf_input(now, room_id, sid, aid, d.first_i as u64, d.count as u64);
        }
        // U3I-7: tick-ratio windows, round boundaries, a lowering's outcome
        self.ds_tick(now, room_id);
        if let Some(sd) = self.sessions.get_mut(&sid).and_then(|s| s.ds.as_mut()) {
            if !sd.input_ack_dirty {
                sd.input_ack_dirty = true;
                sd.input_ack_since = now;
            }
        }
        if halted {
            let assert_halt = matches!(
                self.rooms[&room_id].ds.as_ref().and_then(|d| d.seq.halt_reason().cloned()),
                Some(HaltReason::Assert(_))
            );
            if assert_halt {
                self.counters.ds_halted += 1;
                if self.cfg.evlog {
                    let slot = self.sessions.get(&sid).map(|s| s.slot);
                    self.ev(now, room_id, "ds_halt", vec![("why", "assert".into()), ("aid", aid.into()), ("slot", slot.into())]);
                }
                self.ds_close(now, room_id, ds_close_reason::HALTED);
            }
        }
    }

    /// U3I-7 live mode ([`RelayConfig::l_adapt`] = [`LAdapt::Live`], the
    /// 21 Oct mid-session raise, unchanged): after the sets a DS_INPUT
    /// composed, measure the tick-ratio window (once per [`LR_EVAL_US`])
    /// and, when a raise is wanted, apply it if the newest set is an idle
    /// point.
    fn ds_l_raise(&mut self, now: u64, room_id: u32) {
        if self.cfg.l_adapt != LAdapt::Live {
            return;
        }
        let LPolicy::Auto { min, max, .. } = self.l_policy_for(room_id) else {
            return;
        };
        let max = max.min(dsseq::L_MAX);
        let (eval, l) = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            if ds.seq.is_halted() || ds.data_len as usize != dsseq::K1_RECORD_LEN {
                return;
            }
            let mut eval = None;
            if ds.lr_pending.is_none() && now >= ds.lr_last_eval + LR_EVAL_US {
                ds.lr_last_eval = now;
                eval = ds_tick_ratio(ds, now);
            }
            (eval, ds.seq.l)
        };
        if let Some(w) = eval {
            let (ratio, bursts) = (w.ratio, w.bursts);
            self.log(|| format!("room {} L={} tick window {:?}", room_id, l, w));
            let c = &mut self.counters.l_adapt;
            c.windows += 1;
            c.ratio_last = ratio;
            c.ratio_min = if c.windows == 1 { ratio } else { c.ratio_min.min(ratio) };
            if ratio < LR_RATIO && bursts < LR_MIN_BURSTS {
                // slow without bursts: a station below 60 Hz, not the link
                c.slow_no_bursts += 1;
            }
            if ratio < LR_RATIO && bursts >= LR_MIN_BURSTS && l < max {
                // at least one step; the session rule when it asks for more
                // (what the next DS_OPEN of this lobby room would choose)
                let mut target = l + 1;
                let mut why = String::from("L+1");
                if self.cfg.l_session {
                    let lm = self.room_members_for_l(room_id);
                    if let Some((ls, w)) = self.session_rule(now, room_id, &lm, min, max) {
                        target = target.max(ls);
                        // the rule's "match N of this lobby room" names the next DS_OPEN
                        let w = w.split_once(" of this lobby room: ").map_or(w.as_str(), |x| x.1);
                        why = format!("max(L+1, session {}) | session, running match: {}", ls, w);
                    }
                }
                let target = target.min(max);
                self.counters.l_adapt.wanted += 1;
                eprintln!(
                    "[relay] room {} DataSharing tick ratio {:.3} over {} s (< {}): L {} -> {} at the next idle point ({})",
                    room_id,
                    ratio,
                    LR_WINDOW_US / 1_000_000,
                    LR_RATIO,
                    l,
                    target,
                    why
                );
                if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
                    ds.lr_pending = Some(LRaisePending { target, since: now, ratio, bursts, why });
                }
            }
        }
        let applied = {
            let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else {
                return;
            };
            let Some(p) = ds.lr_pending.clone() else {
                return;
            };
            if !ds.seq.newest_is_idle() {
                return;
            }
            ds.lr_pending = None;
            let from = ds.seq.l;
            let k = p.target.saturating_sub(from);
            match ds.seq.raise_l(k) {
                Ok(sets) => {
                    let first = sets.first().map_or(0, |x| x.n);
                    for set in &sets {
                        push_ring(ds, set, now);
                    }
                    // a fresh measurement at the new L
                    ds.lr_since = now + LR_SETTLE_RAISE_US;
                    ds.tick.raises += 1;
                    ds.tick.note_l(now, ds.seq.l);
                    ds.lr_last_eval = now;
                    Some((from, ds.seq.l, first, sets.len(), ds.epoch, p))
                }
                Err(_) => None,
            }
        };
        let Some((from, to, first, nsets, epoch, p)) = applied else {
            return;
        };
        let wait_ms = now.saturating_sub(p.since) as f64 / 1000.0;
        let c = &mut self.counters;
        c.ds_sets_composed += nsets as u64;
        c.l_adapt.raises += 1;
        c.l_adapt.sets += (to - from) as u64;
        c.l_adapt.l_last = to;
        c.l_adapt.idle_wait_ms_last = wait_ms;
        c.auto_l_last = to;
        let sids = self.rooms[&room_id].sessions();
        for x in sids {
            if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                sd.scan_needed = true;
            }
        }
        let v = ladapt::Verdict { up: true, round: 0, ratio: p.ratio, bursts: p.bursts, since: p.since };
        let why = format!("tick ratio {:.3} over {} s < {}: {}", p.ratio, LR_WINDOW_US / 1_000_000, LR_RATIO, p.why);
        self.l_change_log(now, room_id, epoch, "live", from, to, first, &v, &why);
    }

    fn on_ds_ack(&mut self, now: u64, sid: u64, a: DsAck) {
        let room_id = self.sessions[&sid].room;
        let newest = self
            .rooms
            .get(&room_id)
            .and_then(|r| r.ds.as_ref())
            .filter(|d| d.epoch == a.ds_epoch)
            .map(|d| d.seq.next_n());
        let Some(next_n) = newest else {
            // M6 fix: the ack of a child draining a gracefully closed session
            if let Some(dr) = self
                .sessions
                .get_mut(&sid)
                .and_then(|s| s.ds_drain.as_mut())
                .filter(|dr| dr.sd.epoch == a.ds_epoch)
            {
                let next = a.next as u64;
                if let Some(es) = self.cur_echo_sent {
                    dr.sd.last_echo_sent = dr.sd.last_echo_sent.max(es);
                }
                dr.sd.last_ack_rx = now;
                dr.sd.scan_needed = true;
                if next > dr.sd.ack_next && next <= dr.final_n + 1 {
                    dr.sd.ack_next = next;
                    dr.sd.ack_sack = a.sack;
                    let keep = dr.sd.tx.split_off(&next);
                    dr.sd.tx = keep;
                } else if next == dr.sd.ack_next {
                    dr.sd.ack_sack |= a.sack;
                }
                return;
            }
            self.counters.stale_epoch_drops += 1;
            return;
        };
        let mut bad = false;
        if let Some(sd) = self.sessions.get_mut(&sid).and_then(|s| s.ds.as_mut()) {
            if sd.epoch != a.ds_epoch {
                return;
            }
            let next = a.next as u64;
            // The echo of the datagram carrying this ack tells which of our
            // transmissions the station had seen when it wrote the ack.
            if let Some(es) = self.cur_echo_sent {
                sd.last_echo_sent = sd.last_echo_sent.max(es);
            }
            sd.last_ack_rx = now;
            sd.scan_needed = true;
            if next > next_n {
                bad = true;
            } else if next > sd.ack_next {
                sd.ack_moved_us = now;
                sd.ack_next = next;
                sd.ack_sack = a.sack;
                let keep = sd.tx.split_off(&next);
                sd.tx = keep;
            } else if next == sd.ack_next {
                sd.ack_sack |= a.sack;
            }
        }
        if bad {
            self.violation(now, sid, "DS_ACK beyond newest set");
        }
    }

    // ---------------------------------------------------------- U / C lanes

    fn handle_unreliable(&mut self, now: u64, sid: u64, rec: Record) {
        let (room_id, role_) = {
            let s = &self.sessions[&sid];
            (s.room, s.role)
        };
        match rec {
            Record::DsInput(d) => self.on_ds_input(now, sid, d),
            Record::DsAck(a) => self.on_ds_ack(now, sid, a),
            Record::PartyInput(p) => self.party_input(now, sid, p),
            Record::Beacon(b) if role_ == role::PARENT => self.on_beacon(now, room_id, b),
            Record::Echo(e) => {
                if !e.reply {
                    self.counters.echo_replies += 1;
                    self.queue_item(
                        sid,
                        &Record::Echo(Echo {
                            nonce: e.nonce,
                            reply: true,
                        }),
                        prio::U,
                        0,
                    );
                }
            }
            Record::PathChallenge(x) => {
                self.queue_item(sid, &Record::PathResponse(x), prio::CONTROL, 0);
            }
            Record::PathResponse(x) => {
                let s = self.sessions.get_mut(&sid).unwrap();
                if s.path.challenge == Some(x) && !s.path.validated {
                    s.path.validated = true;
                    s.path.challenge = None;
                    s.path.prev_addr = None;
                    self.counters.path_validated += 1;
                }
            }
            Record::Bye(_) => self.drop_session(now, sid, DropWhy::Left),
            // consumed by the link (Link::receive) when first in the datagram
            Record::SackExt(_) => {}
            _ => self.violation(now, sid, "unreliable record not allowed"),
        }
    }

    fn on_beacon(&mut self, now: u64, room_id: u32, b: Beacon) {
        self.counters.beacons_rx += 1;
        self.party_beacon(room_id, &b);
        let push = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            if !room.started || b.bss_epoch != room.bss_epoch {
                self.counters.stale_epoch_drops += 1;
                return;
            }
            let newer = room.beacon.as_ref().map_or(true, |(c, _)| b.version > c.version);
            if !newer {
                return;
            }
            let framed = encode_framed(None, &Record::Beacon(b.clone()));
            room.beacon = Some((b, framed.clone()));
            let targets: Vec<u64> = (0..8)
                .filter(|&s| room.slot_role[s] == Some(role::CHILD))
                .filter_map(|s| room.slot_session[s])
                .collect();
            (framed, targets)
        };
        let _ = now;
        for t in push.1 {
            if let Some(s) = self.sessions.get_mut(&t) {
                // latest wins: drop older beacons still queued
                s.items.retain(|i| i.bytes.first() != Some(&rt::BEACON));
                s.items.push(OutItem {
                    bytes: push.0.clone(),
                    prio: prio::U,
                    key: 0,
                    origin_us: 0,
                });
                self.counters.beacons_pushed += 1;
            }
        }
    }

    // ---------------------------------------------------------- timers

    pub fn poll(&mut self, now: u64) {
        let ids: Vec<u64> = self.sessions.keys().copied().collect();
        for sid in ids {
            let Some(s) = self.sessions.get_mut(&sid) else {
                continue;
            };
            if s.link.next_deadline(now).map_or(false, |t| t <= now) {
                s.link.on_timers(now);
            }
            let silent = now.saturating_sub(s.link.last_rx_us);
            if silent > self.cfg.t_drop_us {
                self.drop_session(now, sid, DropWhy::Timeout);
                continue;
            }
            // K1: a child member of a running match is declared gone a
            // little earlier (below the game's match mpLifeTime, K1_DROP_US)
            if self.cfg.k1_statue && silent > self.cfg.k1_drop_us && self.k1_eligible(sid) {
                self.drop_session(now, sid, DropWhy::Timeout);
                continue;
            }
            // V3-HOSTMIG F2: the parent of a running match, at the same 4.5 s
            // (its first synthetic round leaves in this poll)
            if self.cfg.host_statue && silent > self.cfg.k1_drop_us && self.hs_eligible(sid) {
                self.drop_session(now, sid, DropWhy::Timeout);
                continue;
            }
            let Some(s) = self.sessions.get_mut(&sid) else {
                continue;
            };
            if silent > self.cfg.t_stall_us && !s.stalled {
                s.stalled = true;
                let (room, slot) = (s.room, s.slot);
                if self.cfg.evlog {
                    let ds = s.ds.is_some();
                    let n = self.evlog.stall(room, slot);
                    if n <= crate::evlog::STALLS_LOGGED {
                        self.ev(now, room, "stall", vec![("slot", slot.into()), ("n", n.into()), ("ds", ds.into())]);
                    }
                    self.slow_stall(now, sid);
                }
                self.member_event(now, room, slot, member_event::STALLED, 0, (silent / 1000).min(65535) as u16);
                self.events.push(RelayEvent::MemberState {
                    room,
                    slot,
                    state: "stalled",
                    rtt_ms: 0,
                });
                continue;
            }
            // path validation retries
            let s = self.sessions.get_mut(&sid).unwrap();
            if !s.path.validated && now >= s.path.sent_us + self.cfg.path_retry_us {
                if s.path.tries < self.cfg.path_max_tries {
                    let mut ch = [0u8; 8];
                    self.rand.fill(&mut ch);
                    s.path.challenge = Some(ch);
                    s.path.sent_us = now;
                    s.path.tries += 1;
                    s.items.push(OutItem {
                        bytes: encode_framed(None, &Record::PathChallenge(ch)),
                        prio: prio::CONTROL,
                        key: 0,
                        origin_us: 0,
                    });
                } else if let Some(prev) = s.path.prev_addr.take() {
                    s.addr = prev;
                    s.path.validated = true;
                    s.path.challenge = None;
                    self.counters.path_reverted += 1;
                } else {
                    s.path.sent_us = now;
                    s.path.tries = 0;
                }
            }
        }
        if self.cfg.host_statue {
            self.host_statue_poll(now);
        }
        // association timeouts
        let room_ids: Vec<u32> = self.rooms.keys().copied().collect();
        for rid in room_ids {
            let expired: Vec<(u8, u16, u32)> = {
                let room = self.rooms.get_mut(&rid).unwrap();
                let bss = room.bss_epoch;
                let mut v = Vec::new();
                room.pending.retain(|p| {
                    if p.deadline_us <= now {
                        v.push((p.child_slot, p.req.req_id, bss));
                        false
                    } else {
                        true
                    }
                });
                v
            };
            for (slot, req, bss) in expired {
                self.counters.assoc_timeout += 1;
                let result = if self.rooms[&rid].parent_sid().is_some() {
                    assoc_result::TIMEOUT
                } else {
                    assoc_result::NO_PARENT
                };
                self.assoc_fail(now, rid, slot, req, bss, result);
            }
        }
        // periodic beacon push (latest wins) and stats
        if now >= self.last_beacon_push + self.cfg.beacon_push_us {
            self.last_beacon_push = now;
            // M3b: not while the room's parent link is stalled (silent
            // > t_stall): a DS parent that stopped transmitting is not heard
            // any more, so the children's beacon-loss path can run instead of
            // a cached beacon keeping it alive until T_drop
            let mut skipped = 0u64;
            let mut kept = 0u64;
            let pushes: Vec<(Vec<u8>, Vec<u64>)> = self
                .rooms
                .values()
                .filter_map(|r| {
                    let (_, f) = r.beacon.as_ref()?;
                    let parent_stalled = r
                        .parent_sid()
                        .and_then(|p| self.sessions.get(&p))
                        .map_or(true, |s| s.stalled);
                    // V3-HOSTMIG F2: under a host statue, and while the
                    // parent of a running match is only stalled (it may
                    // become a statue at 4.5 s), the beacon keeps going so
                    // the children's ~3.3 s BEACON_LOST does not fire
                    let keep = r.hostmig && (r.hs.is_some() || (r.parent_sid().is_some() && self.hs_room_ok(r)));
                    if parent_stalled && keep {
                        kept += 1;
                    } else if parent_stalled {
                        skipped += 1;
                        return None;
                    }
                    let t: Vec<u64> = (0..8)
                        .filter(|&s| r.slot_role[s] == Some(role::CHILD))
                        .filter_map(|s| r.slot_session[s])
                        .collect();
                    Some((f.clone(), t))
                })
                .collect();
            self.counters.beacon_push_skipped_stalled += skipped;
            self.counters.hostmig.beacons_kept += kept;
            for (f, ts) in pushes {
                for t in ts {
                    if let Some(s) = self.sessions.get_mut(&t) {
                        s.items.retain(|i| i.bytes.first() != Some(&rt::BEACON));
                        s.items.push(OutItem {
                            bytes: f.clone(),
                            prio: prio::U,
                            key: 0,
                            origin_us: 0,
                        });
                        self.counters.beacons_pushed += 1;
                    }
                }
            }
        }
        if now >= self.last_stats_push + self.cfg.stats_push_us {
            self.last_stats_push = now;
            self.push_stats();
        }
        self.party_poll(now);
        // B15: deadlines that pass while nothing arrives
        if self.cfg.late_fill {
            self.lf_poll(now);
        }
        // U3I-7: windows that end while nothing is composed, round
        // boundaries (the game's pause between rounds)
        if self.cfg.tick_log || self.cfg.l_adapt == LAdapt::Round {
            let ds_rooms: Vec<u32> = self.rooms.iter().filter(|(_, r)| r.ds.is_some()).map(|(id, _)| *id).collect();
            for rid in ds_rooms {
                self.ds_tick(now, rid);
            }
        }
        // R-1d: the R lanes' global bound (also recounts the running total)
        self.r_held_check(now);
        if self.cfg.seat_map {
            self.seat_map_poll();
        }
        if self.cfg.slow_mark {
            self.slow_mark_poll();
        }
        self.spect_poll(now);
    }

    /// v3.1 NAME-SEAT: a [`RelayEvent::SeatMap`] for every room whose map
    /// changed since the last one (rooms in id order).
    fn seat_map_poll(&mut self) {
        let mut ids: Vec<u32> = self.rooms.keys().copied().collect();
        ids.sort_unstable();
        for id in ids {
            let Some(r) = self.rooms.get_mut(&id) else { continue };
            let m = r.seat_map();
            if m != r.seat_sent {
                r.seat_sent = m;
                self.events.push(RelayEvent::SeatMap { room: id, aids: m });
            }
            // 3.7 X-GIRIS: who is in the open DataSharing session
            let bits = r.ds.as_ref().map_or(0, |d| d.aid_bitmap);
            let slots = (0..8u8).filter(|s| m[*s as usize] < 8 && bits & (1 << m[*s as usize]) != 0).fold(0u8, |b, s| b | (1 << s));
            if slots != r.ds_slots_sent {
                r.ds_slots_sent = slots;
                self.events.push(RelayEvent::DsSlots { room: id, slots });
            }
        }
    }

    fn push_stats(&mut self) {
        let mut per_room: HashMap<u32, Vec<StatsEntry>> = HashMap::new();
        for s in self.sessions.values() {
            let aid = self
                .rooms
                .get(&s.room)
                .and_then(|r| r.slot_aid[s.slot as usize])
                .unwrap_or(if s.role == role::PARENT { 0 } else { NO_AID });
            per_room.entry(s.room).or_default().push(StatsEntry {
                slot: s.slot,
                aid,
                flags: s.stalled as u8,
                rtt_us: s.link.rtt.srtt_us().min(u32::MAX as u64) as u32,
            });
        }
        let ids: Vec<u64> = self.sessions.keys().copied().collect();
        for sid in ids {
            let (room, rec) = {
                let s = &self.sessions[&sid];
                let mut entries = per_room.get(&s.room).cloned().unwrap_or_default();
                self.party_stats_entries(s.room, &mut entries);
                entries.sort_by_key(|e| e.slot);
                entries.truncate(MAX_STATIONS);
                (
                    s.room,
                    Record::Stats(Stats {
                        rtt_us: s.link.rtt.srtt_us().min(u32::MAX as u64) as u32,
                        rttvar_us: s.link.rtt.rttvar_us().min(u32::MAX as u64) as u32,
                        loss_ppm: s.link.stats.rx_loss_ppm(),
                        entries,
                    }),
                )
            };
            let _ = room;
            if let Some(s) = self.sessions.get_mut(&sid) {
                s.items.retain(|i| i.bytes.first() != Some(&rt::STATS));
            }
            self.queue_item(sid, &rec, prio::U, 0);
            let s = &self.sessions[&sid];
            self.events.push(RelayEvent::MemberState {
                room: s.room,
                slot: s.slot,
                state: if s.stalled { "stalled" } else { "connected" },
                rtt_ms: (s.link.rtt.srtt_us() / 1000) as u32,
            });
        }
    }

    // ---------------------------------------------------------- flush

    /// Build and queue datagrams for every session that has something to
    /// send (new records, retransmissions, acks, sets due).
    pub fn flush(&mut self, now: u64) {
        let ids: Vec<u64> = self.sessions.keys().copied().collect();
        let mut overruns: Vec<u64> = Vec::new();
        for sid in ids {
            if self.flush_session(now, sid) {
                overruns.push(sid);
            }
        }
        for sid in overruns {
            self.counters.ds_window_overrun += 1;
            let room = self.sessions.get(&sid).map(|s| s.room);
            if let Some(room) = room {
                // the member can never get the set it misses: halt (I2/I3
                // would otherwise break) and let the game take its path
                if let Some(ds) = self.rooms.get_mut(&room).and_then(|r| r.ds.as_mut()) {
                    ds.seq.halt(HaltReason::Assert("resend window overrun"));
                }
                self.counters.ds_halted += 1;
                if self.cfg.evlog {
                    let s = self.sessions.get(&sid);
                    let (aid, slot) = (s.and_then(|s| s.ds.as_ref()).map(|d| d.aid), s.map(|s| s.slot));
                    self.ev(now, room, "ds_halt", vec![("why", "window_overrun".into()), ("aid", aid.into()), ("slot", slot.into())]);
                }
                self.ds_close(now, room, ds_close_reason::HALTED);
            }
        }
        // SEY-5: spectators after the members (members never wait for them)
        self.spect_flush(now);
    }

    /// Returns true on a resend-window overrun for this member.
    fn flush_session(&mut self, now: u64, sid: u64) -> bool {
        let Relay {
            sessions,
            rooms,
            out,
            counters,
            cfg,
            ..
        } = self;
        let Some(s) = sessions.get_mut(&sid) else {
            return false;
        };
        // backlogged R records enter the link as acks free its window
        while let Some(b) = s.r_backlog.front() {
            if s.link.queue_r(&b.rec, b.tag, b.sparse, b.origin).is_err() {
                break;
            }
            s.r_backlog_bytes -= b.len;
            s.r_backlog.pop_front();
        }
        let mut items = std::mem::take(&mut s.items);
        let mut overrun = false;
        let mut set_keys: Vec<(u64, bool)> = Vec::new();
        let mut redundant: Vec<(u64, bool)> = Vec::new();
        let mut input_ack_opportunistic = false;
        if let Some(sd) = s.ds.as_mut() {
            if let Some(ds) = rooms.get(&s.room).and_then(|r| r.ds.as_ref()) {
                if ds.epoch == sd.epoch && (sd.scan_needed || now >= sd.next_scan_us || sd.input_ack_dirty) {
                    let do_scan = sd.scan_needed || now >= sd.next_scan_us;
                    let mut next_timer = u64::MAX;
                    let srtt = s.link.rtt.srtt_us();
                    let reo = (srtt / 4).max(2_000);
                    let rto = (2 * srtt).max(cfg.link.rto_min_us);
                    // an ack that arrives this long after a transmission
                    // should have covered it (ack waits up to one frame)
                    let fr = cfg.link.frame_us;
                    let overdue = srtt + (4 * s.link.rtt.rttvar_us()).max(fr) + fr;
                    let next_n = ds.seq.next_n();
                    let first_kept = ds.ring.front().map(|x| x.0).unwrap_or(next_n);
                    let mut n = sd.ack_next.max(sd.k);
                    let mut count = 0usize;
                    // M8: a kick makes the oldest unacked sets due, as many
                    // as fill KICK_DATAGRAMS datagrams (all of them in a
                    // small room); the fill carries more where room is left
                    let set_len = ds.ring.front().map_or(1, |x| x.1.len()).max(1);
                    let kick_max = (KICK_DATAGRAMS * MAX_RECORD / set_len).max(1);
                    let mut kicked = 0usize;
                    while do_scan && n < next_n && count < cfg.max_sets_per_flush {
                        let sacked = n > sd.ack_next
                            && n - sd.ack_next - 1 < 32
                            && (sd.ack_sack >> (n - sd.ack_next - 1)) & 1 == 1;
                        if !sacked {
                            let due = match sd.tx.get(&n) {
                                None => Some(true),
                                Some(&(last, cnt)) => {
                                    let back = 1u64
                                        << (cnt.saturating_sub(1)).min(cfg.ds_backoff_max_shift);
                                    if sd.last_echo_sent > last + reo {
                                        counters.ds_resend_echo += 1;
                                        Some(false)
                                    } else if sd.last_ack_rx >= last + overdue {
                                        counters.ds_resend_overdue += 1;
                                        Some(false)
                                    } else if now >= last + rto * back {
                                        counters.ds_resend_timer += 1;
                                        Some(false)
                                    } else if sd.gap_kick && kicked < kick_max {
                                        kicked += 1;
                                        counters.ds_resend_gap += 1;
                                        Some(false)
                                    } else {
                                        next_timer = next_timer.min(last + rto * back);
                                        None
                                    }
                                }
                            };
                            if let Some(first) = due {
                                if n < first_kept {
                                    overrun = true;
                                    break;
                                }
                                let (rn, framed, origin) = &ds.ring[(n - first_kept) as usize];
                                debug_assert_eq!(*rn, n);
                                items.push(OutItem {
                                    bytes: framed.clone(),
                                    prio: prio::F,
                                    key: SET_KEY | n,
                                    origin_us: if first { *origin } else { 0 },
                                });
                                set_keys.push((n, first));
                                count += 1;
                            }
                        }
                        n += 1;
                    }
                    if do_scan {
                        // sets just (re)sent get a timer at now + rto
                        if count > 0 {
                            next_timer = next_timer.min(now + rto);
                        }
                        sd.scan_needed = overrun || (n < next_n);
                        sd.next_scan_us = next_timer;
                        if !sd.scan_needed {
                            sd.gap_kick = false;
                        }
                    }
                    // proactive redundancy: older unacked sets ride along
                    // (M8: with the fill, every datagram that carries a set,
                    // new or resent, is filled)
                    let any_new = set_keys.iter().any(|x| x.1);
                    let carries = if cfg.set_fill { !set_keys.is_empty() } else { any_new };
                    if carries && (cfg.set_redundancy > 1 || cfg.set_fill) {
                        let lo = sd.ack_next.max(sd.k);
                        // an unacked, un-SACKed set already sent (at least
                        // `min_age` ago) and still in the ring: its last tx
                        let cand = |m: u64, min_age: u64| -> Option<u64> {
                            if m < first_kept || set_keys.iter().any(|x| x.0 == m) {
                                return None;
                            }
                            let sacked = m > sd.ack_next
                                && m - sd.ack_next - 1 < 32
                                && (sd.ack_sack >> (m - sd.ack_next - 1)) & 1 == 1;
                            if sacked {
                                return None;
                            }
                            match sd.tx.get(&m) {
                                Some(&(last, _)) if now >= last + min_age => Some(last),
                                _ => None,
                            }
                        };
                        let mut extra = 0usize;
                        let mut m = next_n;
                        while m > lo && extra + 1 < cfg.set_redundancy {
                            m -= 1;
                            if cand(m, cfg.link.frame_us / 2).is_some() {
                                let (_, framed, _) = &ds.ring[(m - first_kept) as usize];
                                items.push(OutItem {
                                    bytes: framed.clone(),
                                    prio: prio::REDUNDANT,
                                    key: SET_KEY | m,
                                    origin_us: 0,
                                });
                                redundant.push((m, false));
                                extra += 1;
                            }
                        }
                        // M8 fill: the remaining unacked sets below the
                        // newest ones, least recently transmitted first (so
                        // consecutive datagrams rotate through a window that
                        // does not fit one datagram); the link packs them
                        // into this datagram's free space in this order and
                        // reports the rest unsent. No minimum age: a copy
                        // sent a moment ago went into the same silence.
                        if cfg.set_fill && m > lo {
                            let mut fill: Vec<(u64, u64)> = (lo..m)
                                .filter_map(|x| cand(x, 0).map(|last| (last, x)))
                                .collect();
                            fill.sort_unstable();
                            for &(_, x) in fill.iter().take(SET_FILL_MAX) {
                                let (_, framed, _) = &ds.ring[(x - first_kept) as usize];
                                items.push(OutItem {
                                    bytes: framed.clone(),
                                    prio: prio::REDUNDANT,
                                    key: SET_KEY | x,
                                    origin_us: 0,
                                });
                                redundant.push((x, true));
                            }
                        }
                    }
                    // The input ack is not latency critical (the runner
                    // repeats unacked inputs at least once per frame period
                    // on its own clock, also while it waits without new
                    // inputs: wm_net.cpp flush, M5 fix round): it rides along
                    // with sets or other traffic, and only forces its own
                    // datagram after 50 ms.
                    if sd.input_ack_dirty || count > 0 {
                        let next = ds.seq.input_ack(sd.aid).unwrap_or(0);
                        let forced = count > 0 || now >= sd.input_ack_since + 50_000;
                        items.push(OutItem {
                            bytes: encode_framed(
                                None,
                                &Record::DsAck(DsAck {
                                    ds_epoch: sd.epoch,
                                    next: next as u32,
                                    sack: 0,
                                }),
                            ),
                            prio: if forced { prio::F } else { prio::REDUNDANT },
                            key: INPUT_ACK_KEY,
                            origin_us: 0,
                        });
                        if forced {
                            sd.input_ack_dirty = false;
                        } else {
                            input_ack_opportunistic = true;
                        }
                    }
                }
            }
        }
        // M6 fix: resend a drained (gracefully closed) session's sets up to
        // its final set until the child acks them all or the drain expires
        let mut drain_keys: Vec<u64> = Vec::new();
        let mut drain_end: Option<bool> = None;
        if s.ds.is_some() {
            if s.ds_drain.is_some() {
                drain_end = Some(false);   // a newer session replaced it
            }
        } else if let Some(dr) = s.ds_drain.as_mut() {
            let ring = rooms
                .get(&s.room)
                .and_then(|r| r.ds_drain.as_ref())
                .filter(|d| d.epoch == dr.sd.epoch);
            match ring {
                None => drain_end = Some(false),
                Some(_) if dr.sd.ack_next > dr.final_n => drain_end = Some(true),
                Some(_) if now >= dr.until => drain_end = Some(false),
                Some(ds) if dr.sd.scan_needed || now >= dr.sd.next_scan_us => {
                    let sd = &mut dr.sd;
                    let srtt = s.link.rtt.srtt_us();
                    let reo = (srtt / 4).max(2_000);
                    let rto = (2 * srtt).max(cfg.link.rto_min_us);
                    let fr = cfg.link.frame_us;
                    let overdue = srtt + (4 * s.link.rtt.rttvar_us()).max(fr) + fr;
                    let first_kept = ds.ring.front().map(|x| x.0).unwrap_or(u64::MAX);
                    let mut next_timer = dr.until;
                    let mut n = sd.ack_next.max(sd.k);
                    while n <= dr.final_n && drain_keys.len() < cfg.max_sets_per_flush {
                        let sacked = n > sd.ack_next
                            && n - sd.ack_next - 1 < 32
                            && (sd.ack_sack >> (n - sd.ack_next - 1)) & 1 == 1;
                        let due = !sacked
                            && match sd.tx.get(&n) {
                                None => true,
                                Some(&(last, cnt)) => {
                                    let back = 1u64
                                        << (cnt.saturating_sub(1)).min(cfg.ds_backoff_max_shift);
                                    if sd.last_echo_sent > last + reo
                                        || sd.last_ack_rx >= last + overdue
                                        || now >= last + rto * back
                                    {
                                        true
                                    } else {
                                        next_timer = next_timer.min(last + rto * back);
                                        false
                                    }
                                }
                            };
                        if due {
                            if n < first_kept || (n - first_kept) as usize >= ds.ring.len() {
                                drain_end = Some(false);   // no longer in the ring
                                break;
                            }
                            let (_, framed, _) = &ds.ring[(n - first_kept) as usize];
                            items.push(OutItem {
                                bytes: framed.clone(),
                                prio: prio::F,
                                key: SET_KEY | n,
                                origin_us: 0,
                            });
                            drain_keys.push(n);
                        }
                        n += 1;
                    }
                    if !drain_keys.is_empty() {
                        next_timer = next_timer.min(now + rto);
                    }
                    sd.scan_needed = n <= dr.final_n && drain_end.is_none();
                    sd.next_scan_us = next_timer;
                }
                Some(_) => {}
            }
        }
        if let Some(done) = drain_end {
            s.ds_drain = None;
            drain_keys.clear();
            if done {
                counters.ds_drains_done += 1;
            } else {
                counters.ds_drains_expired += 1;
            }
        }
        if items.is_empty() && !s.link.wants_flush(now) {
            return overrun;
        }
        // The parent's downlink carries one WM_REPLY per associated child
        // per round (W-gated, up to R_cont = 4 rounds per frame in the
        // lobby), so its datagram budget scales with the number of
        // children: 4 + 4 * children per frame (deviation from the flat
        // 4/frame of PLAN §4.1, see README "Budget").
        if s.role == role::PARENT {
            let kids = rooms
                .get(&s.room)
                .map_or(0, |r| r.assoc.iter().flatten().count() as u64);
            s.link.cfg.budget_per_frame = cfg.link.budget_per_frame * (1 + kids);
        }
        let cap = if s.path.validated {
            None
        } else {
            let allowed = s.path.bytes_in.saturating_mul(3).saturating_sub(s.path.bytes_out);
            Some(allowed as usize)
        };
        // Owner items (beacons, STATS, echo replies, control records) that
        // the frame budget or the amplification cap defers are kept for the
        // next flush instead of being dropped (M3a fix round 1): a child's
        // downlink carries up to 4 rounds per frame plus acks, so at the
        // lobby's round rate the budget was spent when a beacon was queued
        // and nearly every lobby beacon was lost (child BEACON_RECV: 2 in
        // ~5 s instead of one per beacon period). A kept item rides in the
        // next datagram that goes out anyway when it fits. Latest wins for
        // beacons (on_beacon / the periodic push replace a queued one); DS
        // items keep their own resend logic; at most KEEP_ITEMS_MAX wait.
        let mut keep: Vec<(u64, OutItem)> = Vec::new();
        for (i, it) in items.iter_mut().enumerate() {
            if it.key == 0 && it.prio < prio::REDUNDANT {
                it.key = REQUEUE_KEY | i as u64;
                keep.push((it.key, it.clone()));
            }
        }
        let res = s.link.build(now, items, false, cap);
        if !res.unsent_keys.is_empty() && cap.is_some() {
            counters.amp_limited += 1;
        }
        for (k, mut it) in keep {
            if res.unsent_keys.contains(&k) {
                it.key = 0;
                if s.items.len() >= KEEP_ITEMS_MAX {
                    counters.items_dropped += 1;
                    continue;
                }
                counters.items_kept += 1;
                s.items.push(it);
            }
        }
        if let Some(sd) = s.ds.as_mut() {
            for (n, first) in set_keys {
                if res.unsent_keys.contains(&(SET_KEY | n)) {
                    sd.scan_needed = true;
                    continue;
                }
                sd.last_set_tx_us = now;
                let e = sd.tx.entry(n).or_insert((now, 0));
                e.0 = now;
                e.1 += 1;
                if first {
                    counters.ds_sets_sent += 1;
                } else {
                    counters.ds_sets_resent += 1;
                }
            }
            if input_ack_opportunistic && !res.unsent_keys.contains(&INPUT_ACK_KEY) {
                sd.input_ack_dirty = false;
            }
            for (n, fill) in redundant {
                if res.unsent_keys.contains(&(SET_KEY | n)) {
                    continue;
                }
                if let Some(e) = sd.tx.get_mut(&n) {
                    e.0 = now;
                }
                counters.ds_sets_redundant += 1;
                if fill {
                    counters.ds_sets_fill += 1;
                }
            }
        }
        if let Some(dr) = s.ds_drain.as_mut() {
            for n in drain_keys {
                if res.unsent_keys.contains(&(SET_KEY | n)) {
                    dr.sd.scan_needed = true;
                    continue;
                }
                let e = dr.sd.tx.entry(n).or_insert((now, 0));
                let first = e.1 == 0;
                e.0 = now;
                e.1 += 1;
                if !first {
                    counters.ds_drain_resent += 1;
                }
            }
        }
        for d in res.datagrams {
            if !s.path.validated {
                s.path.bytes_out += d.bytes.len() as u64;
            }
            counters.tx_dgrams += 1;
            counters.tx_bytes += d.bytes.len() as u64;
            out.push(Outgoing {
                dst: s.addr,
                bytes: d.bytes,
                origin_us: d.origin_us,
            });
        }
        overrun
    }
}

/// Drop backlogged (not yet sequenced) R records matching `pred`; they
/// never got an rseq, so no tombstone is needed.
fn purge_backlog(s: &mut Session, pred: impl Fn(u8, u64) -> bool) {
    let mut freed = 0usize;
    s.r_backlog.retain(|b| {
        if pred(b.rec.rtype(), b.tag) {
            freed += b.len;
            false
        } else {
            true
        }
    });
    s.r_backlog_bytes -= freed;
}

/// U3I-7 live mode: the tick ratio of the last [`LR_WINDOW_US`] (see the
/// constant), or None before a full window after `lr_since` or with too
/// little counted time.
fn ds_tick_ratio(ds: &RoomDs, now: u64) -> Option<ladapt::LrWindow> {
    let start = now.checked_sub(LR_WINDOW_US)?;
    if start < ds.lr_since {
        return None;
    }
    let w = ladapt::tick_stats(&ds.comp_t, start, u64::MAX, false);
    if w.active_us < LR_MIN_ACTIVE_US {
        return None;
    }
    Some(w)
}

/// V3-HOSTMIG F2: live real children of `room`: associated, not statues,
/// with a relay session, members of the running DataSharing session.
fn hs_live(room: &Room) -> usize {
    (1..=MAX_AID).filter(|a| hs_real_live(room, *a)).count()
}

fn hs_real_live(room: &Room, a: u8) -> bool {
    room.assoc[a as usize].as_ref().map_or(false, |x| {
        !x.statue
            && room.slot_session[x.slot as usize].is_some()
            && room.ds.as_ref().map_or(false, |d| d.seq.member_kj(a).is_some() && !d.seq.is_statue(a))
    })
}

/// QC-PARTY (3.5, ruling 161): live *players* besides the parent: the live
/// real children ([`hs_live`]) plus the V22 virtual stations driven by one
/// of them (a Switch with 3 players is 3, not 1). A virtual station of the
/// parent, or of an owner that is itself gone, does not count.
fn hs_live_players(room: &Room) -> usize {
    (1..=MAX_AID)
        .filter(|a| {
            hs_real_live(room, *a)
                || room.assoc[*a as usize].as_ref().map_or(false, |x| {
                    !x.statue
                        && room.ds.as_ref().map_or(false, |d| {
                            d.seq.member_kj(*a).is_some()
                                && !d.seq.is_statue(*a)
                                && d.seq.driven_owner(*a).map_or(false, |o| o >= 1 && o <= MAX_AID && hs_real_live(room, o))
                        })
                })
        })
        .count()
}

fn push_ring(ds: &mut RoomDs, set: &dsseq::ComposedSet, origin: u64) {
    ladapt::note_composed(ds, set, origin);
    spect::on_push(ds, set, origin);
    let rec = Record::DsSet(DsSet {
        ds_epoch: ds.epoch,
        n: set.n as u32,
        recv_bitmap: set.recv_bitmap,
        data_len: ds.data_len,
        data: set.data.clone(),
    });
    ds.ring.push_back((set.n, encode_framed(None, &rec), origin));
    while ds.ring.len() > dsseq::RESEND_WINDOW as usize {
        ds.ring.pop_front();
    }
}

/// Input of the automatic L choice (built on the relay thread, cheap).
#[derive(Clone, Debug)]
pub struct LInput {
    pub series: Vec<Vec<(f64, Option<f64>)>>,
    pub all_rtt: Vec<f64>,
    pub span_ok: bool,
    /// per member: (slot, history entries, entries used, span s)
    pub members: Vec<(u8, usize, usize, f64)>,
    /// L9 (a short session history): per member whose isolated spike was
    /// clipped (slot, highest per-second RTT us, clip level us, samples
    /// clipped)
    pub spikes: Vec<(u8, u32, u32, u32)>,
}

/// L9: the M5 explanation's note for an input with clipped spikes ("" without).
pub fn spike_note(input: &LInput) -> String {
    if input.spikes.is_empty() {
        return String::new();
    }
    let v: Vec<String> = input
        .spikes
        .iter()
        .map(|(s, top, c, n)| format!("slot{} {:.1} -> {:.1} ms ({} samples)", s, *top as f64 / 1000.0, *c as f64 / 1000.0, n))
        .collect();
    format!(" | isolated spikes clipped: {}", v.join(", "))
}

/// A background L computation request (see `Relay::take_l_jobs`).
#[derive(Clone, Debug)]
pub struct LJob {
    pub room: u32,
    pub input: LInput,
    pub min: u32,
    pub max: u32,
    pub at_us: u64,
    /// R-1c: the replay's row cap ([`RelayConfig::l_replay_rows_max`]);
    /// the worker passes it to [`compute_l_explained_max`].
    pub replay_rows_max: usize,
}

/// PLAN §3.6 automatic L: replay the members' joint history through the
/// sequencer (`replaysim::recommend_l`). With less than 5 s of history per
/// member it falls back to the RTT-quantile rule.
pub fn compute_l(input: &LInput, min: u32, max: u32) -> u32 {
    compute_l_explained(input, min, max).0
}

/// L used when no member has any RTT sample yet (M5 definition, PLAN §3.6
/// needs >= 60 s of lobby history): a conservative 4 (67 ms of input delay).
pub const L_NO_HISTORY: u32 = 4;

/// [`compute_l`] with a one-line explanation of the method and its inputs
/// (logged by the relay at every DS_OPEN, M5). Behaviour by history length:
/// - no samples at all: [`L_NO_HISTORY`];
/// - less than 5 s for some member: the RTT-quantile rule (p99.5 of every
///   member's samples) plus one frame of margin, as fewer samples
///   under-estimate the tail;
/// - 5 s .. 60 s: the replay rule over the history there is (logged as
///   partial);
/// - >= 60 s: the replay rule over the last 60 s (PLAN §3.6).
///
/// R-1c: an input of more than [`L_REPLAY_ROWS_MAX`] history rows takes
/// the RTT-quantile rule instead of a replay
/// ([`compute_l_explained_max`] with another cap).
pub fn compute_l_explained(input: &LInput, min: u32, max: u32) -> (u32, String) {
    compute_l_explained_max(input, min, max, L_REPLAY_ROWS_MAX)
}

/// [`compute_l_explained`] with the replay's row cap `replay_rows_max`
/// ([`RelayConfig::l_replay_rows_max`]; the default is
/// [`L_REPLAY_ROWS_MAX`]).
pub fn compute_l_explained_max(input: &LInput, min: u32, max: u32, replay_rows_max: usize) -> (u32, String) {
    let mut r = input.all_rtt.clone();
    r.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let q = |p: f64| -> f64 {
        if r.is_empty() {
            0.0
        } else {
            r[((r.len() as f64 * p) as usize).min(r.len() - 1)]
        }
    };
    let spans: Vec<f64> = input
        .series
        .iter()
        .map(|s| s.last().map(|x| x.0).unwrap_or(0.0) / 1000.0)
        .collect();
    let min_span = spans.iter().cloned().fold(f64::INFINITY, f64::min);
    let per_member: Vec<String> = input
        .members
        .iter()
        .map(|(sl, all, used, span)| format!("slot{}:{}/{}@{:.1}s", sl, used, all, span))
        .collect();
    let stats = format!(
        "[{}] {} member series, history {:.1} s (shortest), {} RTT samples, RTT p50 {:.1} / p99 {:.1} / p99.5 {:.1} / max {:.1} ms",
        per_member.join(" "),
        input.series.len(),
        if min_span.is_finite() { min_span } else { 0.0 },
        r.len(),
        q(0.5),
        q(0.99),
        q(0.995),
        r.last().cloned().unwrap_or(0.0)
    );
    if input.series.is_empty() || r.is_empty() {
        let l = L_NO_HISTORY.clamp(min, max);
        return (l, format!("no history: conservative default L={} ({})", l, stats));
    }
    if !input.span_ok {
        let l = (dsseq::l_from_rtt_quantile(q(0.995)) + 1).clamp(min, max);
        return (l, format!("history < 5 s: RTT-quantile rule p99.5 + 1 frame -> L={} ({})", l, stats));
    }
    let rows: usize = input.series.iter().map(|s| s.len()).sum();
    if rows > replay_rows_max {
        // R-1c: more datagrams than a real lobby sends; no replay
        let l = (dsseq::l_from_rtt_quantile(q(0.995)) + 1).clamp(min, max);
        return (
            l,
            format!(
                "history of {} rows > {} (R-1c, no replay): RTT-quantile rule p99.5 + 1 frame -> L={} ({})",
                rows, replay_rows_max, l, stats
            ),
        );
    }
    let partial = min_span < 59.0;
    let n = input.series.len().min(8);
    let secs = input.series[..n]
        .iter()
        .map(|s| s.last().map(|x| x.0).unwrap_or(0.0) / 1000.0)
        .fold(f64::INFINITY, f64::min)
        .max(1.0);
    let series = &input.series;
    let mut mk = |l: u32| {
        let cfg = replaysim::ReplayCfg {
            n,
            l,
            pacing: replaysim::Pacing::Even,
            seconds: secs,
            phases: None,
            seed: 7,
            delta_ms: 8.0,
        };
        let ups: Vec<Box<dyn replaysim::DelayModel>> = series[..n]
            .iter()
            .map(|s| Box::new(replaysim::SeriesLink::new(s, 0.0)) as Box<dyn replaysim::DelayModel>)
            .collect();
        let downs: Vec<Box<dyn replaysim::DelayModel>> = series[..n]
            .iter()
            .map(|s| Box::new(replaysim::SeriesLink::new(s, 0.0)) as Box<dyn replaysim::DelayModel>)
            .collect();
        (cfg, ups, downs)
    };
    let rec = replaysim::recommend_l(&mut mk, min, max);
    let per: Vec<String> = rec
        .per_l
        .iter()
        .map(|(l, sp, pe)| format!("L{}:{:.2}%/{:.2}%", l, sp * 100.0, pe * 100.0))
        .collect();
    (
        rec.l,
        format!(
            "replay of {} history (targets ticks >= 99.5 %, P(loop > L*F) <= 0.5 %; {}) -> L={} ({}; {})",
            if partial { "the partial (< 60 s)" } else { "60 s of" },
            if rec.met_targets { "met" } else { "not met under L_MAX: the game waits instead" },
            rec.l,
            per.join(" "),
            stats
        ),
    )
}

#[cfg(test)]
mod session_l_tests {
    use super::*;

    fn m(slot: u8, p50: f64, q: f64, total: f64, matched: f64) -> SessMember {
        SessMember {
            slot,
            p50_ms: p50,
            q_ms: q,
            total_s: total,
            match_s: matched,
        }
    }

    #[test]
    fn calm_lan_stays_native_with_any_history() {
        for (t, mt) in [(5.0, 0.0), (30.0, 10.0), (600.0, 500.0)] {
            let (l, why) = session_l(&[m(0, 3.0, 6.0, t, mt), m(1, 3.0, 7.0, t, mt)], 2, 9).unwrap();
            assert_eq!(l, 2, "{}", why);
        }
    }

    #[test]
    fn spiky_wifi_long_history_uses_the_quantile() {
        // p99.5 100 ms over minutes of matches: ceil((100 + 8) / 16.7) = 7
        let (l, why) = session_l(&[m(0, 22.0, 100.0, 400.0, 300.0), m(1, 21.0, 40.0, 400.0, 300.0)], 2, 9).unwrap();
        assert_eq!(l, 7, "{}", why);
        assert!(why.contains("margin x1"), "{}", why);
    }

    #[test]
    fn short_history_widens_the_margin_and_caps_at_l_max() {
        // lobby only (< 20 s): excess over p50 doubled
        let (l, why) = session_l(&[m(0, 22.0, 40.0, 10.0, 0.0)], 2, 9).unwrap();
        // 22 + 2 x 18 = 58 ms -> ceil(66 / 16.7) = 4
        assert_eq!(l, 4, "{}", why);
        // < 60 s of match data: x1.5; 22 + 1.5 x 78 = 139 -> 9
        let (l, why) = session_l(&[m(0, 22.0, 100.0, 50.0, 30.0)], 2, 9).unwrap();
        assert_eq!(l, 9, "{}", why);
        // never above max / L_MAX
        let (l, why) = session_l(&[m(0, 22.0, 400.0, 900.0, 800.0)], 2, 9).unwrap();
        assert_eq!(l, 9, "{}", why);
        assert!(why.contains("capped"), "{}", why);
        let (l, _) = session_l(&[m(0, 22.0, 400.0, 900.0, 800.0)], 2, 20).unwrap();
        assert_eq!(l, dsseq::L_MAX);
        assert!(session_l(&[], 2, 9).is_none());
    }

    #[test]
    fn slot_history_is_time_weighted() {
        let mut h = SlotSessHist::new();
        let mut t = 1_000_000u64;
        // 60 s at 60 Hz with 20 ms RTT
        for _ in 0..3600 {
            t += 16_667;
            h.add(t, 20_000, true);
        }
        // one 300 ms hold: nothing arrives for 300 ms, then a burst of the
        // held datagrams carrying 300..17 ms of RTT
        t += 300_000;
        for k in 0..18u32 {
            h.add(t + k as u64 * 100, 300_000 - k * 16_667, true);
        }
        assert!((h.total_us as f64 / 1e6 - 60.3).abs() < 0.1, "{}", h.total_us);
        assert!(h.match_us == h.total_us);
        // the spike holds ~0.5 % of the time: p99 is still calm, p99.6 sees it
        assert_eq!(h.quantile_ms(0.5), 21.0);
        assert_eq!(h.quantile_ms(0.99), 21.0);
        assert!(h.quantile_ms(0.996) >= 255.0, "{}", h.quantile_ms(0.996));
        // a gap between two games counts nothing
        let before = h.total_us;
        h.add(t + 10_000_000, 500_000, false);
        assert_eq!(h.total_us, before);
        assert!(h.quantile_ms(0.996) <= SESS_BUCKETS as f64);
    }

    /// C-ISTEK (H-149): the 4 Dec live pattern. A 10-minute match at 60 Hz
    /// with a 40-50 ms link; six stalls of 1.3-1.9 s (the station's datagrams
    /// stop, then the held ones come in a burst whose round trips start at the
    /// stall's length and shrink), and one 25-s disconnect. The old weighting
    /// (below: `legacy_add`) gave the 255-ms bucket 0.5 s per stall plus the
    /// drain: session p99.5 = 256 ms -> a request of L = 16. Now the stalls
    /// are not latency.
    fn live_night(h: &mut SlotSessHist, legacy: bool) {
        fn legacy_add(h: &mut SlotSessHist, now: u64, rtt_us: u32) {
            let dt = now.saturating_sub(h.last_us);
            let w = if h.last_us == 0 || dt > SESS_GAP_RESET_US { 0 } else { dt.min(SESS_WEIGHT_CAP_US) };
            h.last_us = now;
            if w == 0 {
                return;
            }
            let b = ((rtt_us / 1000) as usize).min(SESS_BUCKETS - 1);
            h.w_us[b] += w;
            h.total_us += w;
            h.match_us += w;
        }
        let mut t = 1_000_000u64;
        let mut f = 0u64;
        let stalls_at = [60u64, 150, 240, 330, 420, 510];
        let mut next_stall = 0;
        let mut disconnected = false;
        while t < 601_000_000 {
            let sec = t / 1_000_000;
            if next_stall < stalls_at.len() && sec >= stalls_at[next_stall] {
                // the stall: 1.3 s (1.9 s for the last two), then the burst of what was held, 1 ms apart, the round
                // trips from the stall's length down to normal over about 1 s
                let len = if next_stall >= 4 { 1_900_000u64 } else { 1_300_000 };
                t += len;
                let n = 60u64;
                for k in 0..n {
                    let rtt = (len - (len - 45_000) * k / n) as u32;
                    t += 16_000;
                    if legacy {
                        legacy_add(h, t, rtt);
                    } else {
                        h.add(t, rtt, true);
                    }
                }
                next_stall += 1;
                continue;
            }
            if !disconnected && sec >= 300 {
                // a 25-s disconnect: nothing arrives, then the station is back (a gap counts 0 in both)
                disconnected = true;
                t += 25_000_000;
            }
            t += 16_715;
            f += 1;
            let rtt = (40_000 + (f * 7 % 11) as u32 * 1000) as u32;
            if legacy {
                legacy_add(h, t, rtt);
            } else {
                h.add(t, rtt, true);
            }
        }
    }

    #[test]
    fn stalls_do_not_pin_the_session_p995() {
        let mut old = SlotSessHist::new();
        live_night(&mut old, true);
        assert_eq!(old.quantile_ms(SESS_Q), 256.0, "the old weighting pins the p99.5 at the top bucket (the test is sensitive)");
        let l_old = dsseq::l_from_rtt_quantile_uncapped(old.quantile_ms(0.5) + (old.quantile_ms(SESS_Q) - old.quantile_ms(0.5)));
        assert_eq!(l_old, 16, "the 4 Dec request");
        let mut h = SlotSessHist::new();
        live_night(&mut h, false);
        assert_eq!(h.stalls, 7, "six stalls and the 25-s disconnect");
        let (p50, q) = (h.quantile_ms(0.5), h.quantile_ms(SESS_Q));
        assert!(q <= 60.0, "p99.5 {} must be the link's own tail", q);
        let l = dsseq::l_from_rtt_quantile_uncapped(p50 + (q - p50));
        assert!(l <= 5, "L {} for a 40-50 ms link (the old request was {})", l, l_old);
        eprintln!("c-istek 4-Dec pattern: old p99.5 {} ms -> L {}; new p50 {} p99.5 {} ms -> L {}", old.quantile_ms(SESS_Q), l_old, p50, q, l);
        // the session rule: one member, history long (margin 1)
        let m = SessMember { slot: 3, p50_ms: p50, q_ms: q, total_s: h.total_us as f64 / 1e6, match_s: h.match_us as f64 / 1e6 };
        let (l, why) = session_l(&[m], 2, 9).unwrap();
        assert!(l <= 5, "{} {}", l, why);
    }

    /// C-ISTEK: what is not a stall still counts. A link that is slow all the
    /// time (datagrams every 16 ms with 300 ms round trips), a 300-ms hold
    /// (below the stall silence) and the lobby (not in a match) are as before.
    #[test]
    fn slow_links_and_short_holds_still_count() {
        let mut h = SlotSessHist::new();
        let mut t = 1_000_000u64;
        for _ in 0..3600 {
            t += 16_667;
            h.add(t, 300_000, true);
        }
        assert_eq!(h.stalls, 0);
        assert_eq!(h.quantile_ms(SESS_Q), 256.0, "a far link keeps its own (top) bucket");
        // lobby (in_match false): a 1.3-s silence still counts as before
        let mut l = SlotSessHist::new();
        let mut t = 1_000_000u64;
        for _ in 0..600 {
            t += 16_667;
            l.add(t, 20_000, false);
        }
        t += 1_300_000;
        l.add(t, 1_300_000, false);
        assert_eq!(l.stalls, 0);
        assert!(l.total_us >= 10_000_000 + 400_000, "{}", l.total_us);
    }

    /// 10 s of lobby at 20-29 ms, with held bursts (84 ms, then 67/50/33 ms)
    /// in the given seconds
    fn lobby(spike_secs: &[u64]) -> SlotSessHist {
        let mut h = SlotSessHist::new();
        let mut t = 1_000_000u64;
        let mut f = 0u64;
        while t < 11_000_000 {
            t += 16_715;
            f += 1;
            let rtt = if spike_secs.contains(&(t / 1_000_000)) && t % 1_000_000 < 70_000 {
                84_000
            } else {
                20_000 + (f * 7 % 10) as u32 * 1000
            };
            h.add(t, rtt, false);
        }
        h
    }

    /// L9: the short history's tail leaves an isolated spike out (one moment
    /// above every other by a frame) and keeps a spike two moments saw.
    #[test]
    fn spike_tail_leaves_only_an_isolated_spike_out() {
        let calm = lobby(&[]);
        assert_eq!(calm.spike_tail_ms(SESS_Q), calm.quantile_ms(SESS_Q));
        assert_eq!(calm.sec_top2_ms(), (30.0, 30.0));
        let one = lobby(&[5]);
        assert_eq!(one.quantile_ms(SESS_Q), 85.0, "one 84-ms hold holds the p99.5 of 10 s");
        assert_eq!(one.sec_top2_ms(), (85.0, 30.0));
        assert_eq!(one.spike_tail_ms(SESS_Q), calm.quantile_ms(SESS_Q), "the spike's samples left out: the calm tail");
        assert_eq!(one.quantile_below_ms(SESS_Q, SESS_BUCKETS), one.quantile_ms(SESS_Q));
        assert!(one.quantile_below_ms(0.5, 30) <= one.quantile_ms(0.5));
        let two = lobby(&[3, 8]);
        assert_eq!(two.sec_top2_ms(), (85.0, 85.0));
        assert_eq!(two.spike_tail_ms(SESS_Q), 85.0, "a spike two seconds saw is kept");
        // within one frame of the second highest: not isolated
        let mut near = lobby(&[]);
        near.add(11_500_000, 45_000, false);
        assert_eq!(near.sec_top2_ms(), (46.0, 30.0));
        assert_eq!(near.spike_tail_ms(SESS_Q), near.quantile_ms(SESS_Q));
        // the session rule with the filtered tail: 27 + 2 x (30 - 27) = 33 ms -> L = 3
        let m = |q: f64| SessMember { slot: 0, p50_ms: one.quantile_ms(0.5), q_ms: q, total_s: 10.0, match_s: 0.0 };
        assert_eq!(session_l(&[m(one.quantile_ms(SESS_Q))], 2, 9).unwrap().0, 9);
        assert_eq!(session_l(&[m(one.spike_tail_ms(SESS_Q))], 2, 9).unwrap().0, 3);
    }

    /// L9: the M5 history's clip level (per-second maxima of the samples).
    #[test]
    fn spike_clip_needs_one_isolated_moment() {
        // one sample per 100 ms over seconds 1..=7 at 22 ms, with `extra` (t_us, rtt_us) samples
        let s = |extra: &[(u64, u32)]| {
            let mut v: Vec<(u64, u32)> = (10..80).map(|k| (k * 100_000, 22_000)).collect();
            v.extend_from_slice(extra);
            v.sort();
            spike_clip_us(v.into_iter())
        };
        assert_eq!(s(&[]), None);
        assert_eq!(spike_clip_us([(1_000_000, 90_000), (1_500_000, 20_000)].into_iter()), None, "one second only");
        assert_eq!(spike_clip_us([(1_000_000, 22_000), (2_000_000, 90_000)].into_iter()), None, "no second outside the spike's");
        assert_eq!(s(&[(4_050_000, 90_000)]), Some((90_000, 22_000)));
        // a burst across a second boundary is one moment
        assert_eq!(s(&[(3_990_000, 90_000), (4_010_000, 70_000)]), Some((90_000, 22_000)));
        // two spikes 3 s apart: not isolated; 1 s apart: one moment
        assert_eq!(s(&[(2_050_000, 85_000), (5_050_000, 90_000)]), None);
        assert_eq!(s(&[(4_050_000, 85_000), (5_050_000, 90_000)]), Some((90_000, 22_000)));
        // a frame above the rest at least
        assert_eq!(s(&[(4_050_000, 22_000 + SPIKE_ISOLATED_US)]), Some((38_715, 22_000)));
        assert_eq!(s(&[(4_050_000, 22_000 + SPIKE_ISOLATED_US - 1)]), None, "less than a frame above");
    }

    /// L9: SecTop keeps enough seconds for the outside maximum (top two next
    /// to the highest), and an equal maximum keeps the earlier second first.
    #[test]
    fn sec_top_outside_maximum() {
        let mut t = SecTop::default();
        for (sec, v) in [(1u64, 30u32), (2, 50), (4, 70), (5, 80), (6, 75), (9, 40), (12, 35)] {
            t.add(sec, v);
        }
        assert_eq!(t.top2(), (80, 50), "4 and 6 are next to 5; the highest outside is second 2");
        let mut e = SecTop::default();
        for (sec, v) in [(3u64, 85u32), (4, 85), (5, 60), (9, 20)] {
            e.add(sec, v);
        }
        assert_eq!(e.top2(), (85, 60), "the earlier 85 (second 3) is the top: second 5 is outside");
        assert_eq!(SecTop::default().top2(), (0, 0));
    }
}

/// R-1 (stage 2 review of F4): `l_input`'s lost-datagram fill is bounded per
/// member, and real histories are filled exactly as before.
#[cfg(test)]
mod l_input_fill_tests {
    use super::*;

    /// `n` entries `period_us` apart from t = 1 s, RTT 2 ms, seq stepping by `step`
    fn seg(n: u32, period_us: u64, step: u32) -> VecDeque<(u64, u32, u32)> {
        (0..n).map(|i| (1_000_000 + i as u64 * period_us, 1 + i * step, 2_000)).collect()
    }

    /// the room's parked histories (slot -> segments) through `l_input`
    fn input(parked: Vec<(u8, Vec<VecDeque<(u64, u32, u32)>>)>) -> LInput {
        let mut r = Relay::new(RelayConfig::lan());
        let id = r.open_room(0, "fill", &[], 1_000_000, false);
        let mut members = Vec::new();
        for (slot, segs) in parked {
            r.rooms.get_mut(&id).unwrap().slot_hist[slot as usize] = segs;
            members.push((slot, 1_000 + slot as u64)); // no live session: the parked history counts
        }
        r.l_input(id, &members, 60.0, false)
    }

    fn lost_rows(s: &[(f64, Option<f64>)]) -> usize {
        s.iter().filter(|x| x.1.is_none()).count()
    }

    #[test]
    fn hostile_seq_jumps_stay_within_the_budget() {
        // every seq +99,999 at HIST_MAX entries (3 ms apart, inside the 60 s window): ~1.6 G rows before
        let inp = input(vec![(1, vec![seg(HIST_MAX as u32, 3_000, 99_999)])]);
        assert_eq!(inp.series.len(), 1);
        assert_eq!(inp.series[0].len(), HIST_MAX);
        assert_eq!(lost_rows(&inp.series[0]), 0);
        // +5,000: three gaps fit the budget (3 x 4,999), the rest are not filled
        let inp = input(vec![(1, vec![seg(HIST_MAX as u32, 3_000, 5_000)])]);
        assert_eq!(lost_rows(&inp.series[0]), 3 * 4_999);
        // eight members with earlier segments: the budget is per member, across its segments
        let parked: Vec<(u8, Vec<VecDeque<(u64, u32, u32)>>)> = (0..8u8)
            .map(|s| (s, vec![seg(4_000, 3_000, 9_000), seg(4_000, 3_000, 9_000)]))
            .collect();
        let inp = input(parked);
        assert_eq!(inp.series.len(), 8);
        for s in &inp.series {
            assert!(lost_rows(s) <= L_FILL_MAX as usize);
            assert_eq!(lost_rows(s), (L_FILL_MAX / 8_999 * 8_999) as usize);
        }
    }

    #[test]
    fn real_losses_are_filled_as_before() {
        // one lost datagram between every pair: HIST_MAX gaps of 1 row use the budget exactly
        let inp = input(vec![(2, vec![seg(HIST_MAX as u32 + 1, 3_000, 2)])]);
        assert_eq!(lost_rows(&inp.series[0]), L_FILL_MAX as usize);
        assert_eq!(inp.series[0].len(), HIST_MAX + 1 + L_FILL_MAX as usize);
        // one more lost datagram no longer fits: that gap stays unfilled
        let mut h = seg(HIST_MAX as u32 + 1, 3_000, 2);
        h.back_mut().unwrap().1 += 1;
        let inp = input(vec![(2, vec![h])]);
        assert_eq!(lost_rows(&inp.series[0]), L_FILL_MAX as usize - 1);
        // a lobby-like history with a 2 s outage (120 lost) and scattered single losses: all filled, evenly spaced
        let mut h: VecDeque<(u64, u32, u32)> = VecDeque::new();
        let (mut t, mut seq, mut lost) = (1_000_000u64, 1u32, 0usize);
        for i in 0..3_000u32 {
            h.push_back((t, seq, 3_000));
            let skip: u32 = if i == 1_800 { 120 } else if i % 50 == 7 { 1 } else { 0 };
            lost += skip as usize;
            seq += 1 + skip;
            t += 16_715 * (1 + skip as u64);
        }
        let inp = input(vec![(0, vec![h])]);
        assert_eq!(lost_rows(&inp.series[0]), lost);
        assert!(inp.series[0].windows(2).all(|w| w[1].0 > w[0].0));
    }
}

/// R-1b / R-1c: the automatic L's work stays bounded -- one background job
/// per room at a time within `L_JOB_ROWS_MAX` rows, one choice per room per
/// `L_OPEN_MIN_US` at DS_OPEN -- and real rooms see none of it.
#[cfg(test)]
mod l_bound_tests {
    use super::*;

    /// one slot's segment: `n` entries `period_us` apart from `t0`, RTT
    /// `rtt` us, seq stepping by `step`
    fn seg(t0: u64, n: u32, period_us: u64, step: u32, rtt: u32) -> VecDeque<(u64, u32, u32)> {
        (0..n).map(|i| (t0 + i as u64 * period_us, 1 + i * step, rtt)).collect()
    }

    /// a real 60 s lobby of `players`: the parent ~290 datagrams/s, children
    /// ~150/s, ~3 % lost, RTT 20-40 ms; ends at `t_end` us
    fn real_lobby(players: u8, t_end: u64, seed: u64) -> Vec<(u8, Vec<VecDeque<(u64, u32, u32)>>)> {
        let mut rng = Rng::new(seed);
        (0..players)
            .map(|slot| {
                let rate = if slot == 0 { 290 } else { 150 };
                let n = rate * 60;
                let period = 1_000_000 / rate as u64;
                let t0 = t_end - n as u64 * period;
                let mut h: VecDeque<(u64, u32, u32)> = VecDeque::new();
                for i in 0..n {
                    let rtt = 20_000 + rng.below(20_000) as u32;
                    if !rng.chance(0.03) {
                        h.push_back((t0 + i as u64 * period, 1 + i, rtt));
                    }
                }
                (slot, vec![h])
            })
            .collect()
    }

    /// the largest history `l_input` takes per slot (R-1c): five segments
    /// of HIST_MAX entries inside the 60 s window, the first spending the
    /// whole fill budget on one gap
    fn hostile_lobby(t_end: u64) -> Vec<(u8, Vec<VecDeque<(u64, u32, u32)>>)> {
        let per = HIST_MAX as u32;
        let dt = 59_000_000 / (5 * per as u64);
        (0..8u8)
            .map(|slot| {
                let mut segs = Vec::new();
                for k in 0..5u64 {
                    let t0 = t_end - (5 - k) * per as u64 * dt;
                    let mut s = seg(t0, per, dt, 1, 2_000);
                    if k == 0 {
                        for e in s.iter_mut().skip(1) {
                            e.1 += L_FILL_MAX;
                        }
                    }
                    segs.push(s);
                }
                (slot, segs)
            })
            .collect()
    }

    fn relay(async_l: bool) -> Relay {
        let mut cfg = RelayConfig::lan();
        cfg.l_policy = LPolicy::auto(9);
        cfg.async_l = async_l;
        Relay::new(cfg)
    }

    /// a started room whose parent (slot 0) and members have these
    /// histories (parked: no live relay session, as `l_input` allows)
    fn room(r: &mut Relay, name: &str, hist: Vec<(u8, Vec<VecDeque<(u64, u32, u32)>>)>) -> (u32, Vec<(u8, u64)>) {
        let id = r.open_room(0, name, &[], 3_600_000_000, false);
        let room = r.rooms.get_mut(&id).unwrap();
        room.started = true;
        room.slot_role[0] = Some(role::PARENT);
        room.slot_session[0] = Some(90_000 + id as u64);
        for (slot, segs) in hist {
            room.slot_hist[slot as usize] = segs;
        }
        let members = r.room_members_for_l(id);
        (id, members)
    }

    fn rows(j: &LJob) -> usize {
        j.input.series.iter().map(|s| s.len()).sum()
    }

    #[test]
    fn real_rooms_get_a_job_every_10_s_as_before() {
        let mut r = relay(true);
        let t = 100_000_000u64;
        let (a, _) = room(&mut r, "A", real_lobby(8, t, 1));
        let (b, _) = room(&mut r, "B", real_lobby(3, t, 2));
        let mut at = Vec::new();
        // the IO shell: answers back within the poll, one poll per second
        for k in 0..35u64 {
            let now = t + k * 1_000_000;
            for j in r.take_l_jobs(now) {
                assert!(rows(&j) < 100_000, "a real room's job: {} rows", rows(&j));
                at.push((j.room, j.at_us - t));
                r.set_l_result_why(j.room, 3, j.at_us, 1.0, "test".into());
            }
        }
        // (rooms are visited in hash order)
        at.sort_by_key(|x| (x.1, x.0));
        let mut want: Vec<(u32, u64)> = (0..4u64).flat_map(|k| [(a, k * 10_000_000), (b, k * 10_000_000)]).collect();
        want.sort_by_key(|x| (x.1, x.0));
        assert_eq!(at, want);
        assert!(r.l_jobs_out.is_empty());
    }

    /// NET-L EQ-3: a host whose lobby history holds HIST_MAX entries spans
    /// ~56 s at 290 datagrams/s, so the background result never counted as
    /// full (every live DS_OPEN replayed on the relay thread); with
    /// `l_bg_cap` it does, and a short history still does not.
    #[test]
    fn netl_bg_cap_counts_a_capacity_full_history() {
        for (cap, want) in [(false, false), (true, true)] {
            let mut r = relay(true);
            r.cfg.l_bg_cap = cap;
            let t = 100_000_000u64;
            let mut lobby = real_lobby(4, t, 7);
            // the host's ring as the relay keeps it: the newest HIST_MAX entries
            let h = &mut lobby[0].1[0];
            while h.len() > HIST_MAX {
                h.pop_front();
            }
            let (a, _) = room(&mut r, "A", lobby);
            let jobs = r.take_l_jobs(t);
            assert_eq!(jobs.len(), 1);
            let span = jobs[0].input.members.iter().find(|m| m.0 == 0).unwrap().3;
            assert!(span > 50.0 && span < 59.0, "host span {}", span);
            r.set_l_result_why(a, 4, jobs[0].at_us, 1.0, "test".into());
            assert_eq!(r.rooms[&a].cached_l_full, want, "l_bg_cap {}", cap);
        }
        // a short history (20 s at the host's rate, far from HIST_MAX) stays not full
        let mut r = relay(true);
        r.cfg.l_bg_cap = true;
        let t = 100_000_000u64;
        let mut lobby = real_lobby(2, t, 8);
        for (_, segs) in lobby.iter_mut() {
            let h = &mut segs[0];
            let keep = h.len() / 3;
            while h.len() > keep {
                h.pop_front();
            }
        }
        let (a, _) = room(&mut r, "B", lobby);
        let jobs = r.take_l_jobs(t);
        r.set_l_result_why(a, 4, jobs[0].at_us, 1.0, "test".into());
        assert!(!r.rooms[&a].cached_l_full);
    }

    #[test]
    fn one_job_per_room_until_it_is_answered() {
        let mut r = relay(true);
        let t = 100_000_000u64;
        let (a, _) = room(&mut r, "A", real_lobby(4, t, 3));
        let first = r.take_l_jobs(t);
        assert_eq!(first.len(), 1);
        // a worker that does not keep up: no second job for the room (before: one more every 10 s)
        for k in 1..=30u64 {
            assert!(r.take_l_jobs(t + k * 1_000_000).is_empty(), "poll {}", k);
        }
        r.set_l_result_why(a, 4, first[0].at_us, 9_000.0, "late".into());
        let next = r.take_l_jobs(t + 31_000_000);
        assert_eq!(next.len(), 1);
        assert_eq!(next[0].at_us, t + 31_000_000);
        // an answer for a room that has closed since still frees its place
        r.close_room(t + 31_500_000, a);
        r.set_l_result_why(a, 4, next[0].at_us, 1.0, "closed".into());
        assert!(r.l_jobs_out.is_empty());
    }

    #[test]
    fn jobs_out_stay_within_the_row_budget() {
        let mut r = relay(true);
        let t = 100_000_000u64;
        let (h1, _) = room(&mut r, "H1", hostile_lobby(t));
        let (h2, _) = room(&mut r, "H2", hostile_lobby(t));
        let (real, _) = room(&mut r, "R", real_lobby(8, t, 4));
        // (rooms are visited in hash order) the largest input fits alone, a
        // second one does not, a real room's still does next to it
        let check = |jobs: &[LJob]| {
            let hostile: Vec<&LJob> = jobs.iter().filter(|j| j.room == h1 || j.room == h2).collect();
            assert_eq!(hostile.len(), 1, "{:?}", jobs.iter().map(|j| (j.room, rows(j))).collect::<Vec<_>>());
            assert_eq!(rows(hostile[0]), 8 * (5 * HIST_MAX + L_FILL_MAX as usize));
            assert!(jobs.iter().any(|j| j.room == real));
            assert_eq!(jobs.len(), 2);
        };
        let jobs = r.take_l_jobs(t);
        check(&jobs);
        assert!(r.l_jobs_out.values().sum::<usize>() <= L_JOB_ROWS_MAX);
        // the skipped room counts as asked: next try in 10 s, not at every poll
        assert!(r.take_l_jobs(t + 1_000_000).is_empty());
        for j in &jobs {
            r.set_l_result_why(j.room, 2, j.at_us, 1.0, String::new());
        }
        assert!(r.l_jobs_out.is_empty());
        assert!(r.take_l_jobs(t + 2_000_000).is_empty());
        let later = r.take_l_jobs(t + 10_000_000);
        check(&later);
    }

    #[test]
    fn ds_open_choice_once_per_room_per_interval() {
        let mut r = relay(false);
        let t = 100_000_000u64;
        let (id, members) = room(&mut r, "D", real_lobby(4, t, 5));
        let (l1, why1) = r.choose_l(t, id, &members);
        assert_eq!(r.counters.auto_l_runs, 1);
        assert!(why1.contains("computed now"), "{}", why1);
        // a DS_OPEN storm inside 10 s: the first choice, no replay
        for k in 1..100u64 {
            let (l, why) = r.choose_l(t + k * 100_000, id, &members);
            assert_eq!(l, l1);
            assert!(why.contains("reused") && why.contains("R-1b"), "{}", why);
        }
        let (l, _) = r.choose_l(t + L_OPEN_MIN_US - 1, id, &members);
        assert_eq!((l, r.counters.auto_l_runs), (l1, 1));
        // from 10 s on: chosen again, as a fresh relay would
        let (l2, why2) = r.choose_l(t + L_OPEN_MIN_US, id, &members);
        assert_eq!(r.counters.auto_l_runs, 2);
        assert!(why2.contains("computed now") && !why2.contains("reused"), "{}", why2);
        let mut fresh = relay(false);
        let (fid, fm) = room(&mut fresh, "D", real_lobby(4, t, 5));
        let (lf, whyf) = fresh.choose_l(t + L_OPEN_MIN_US, fid, &fm);
        assert_eq!((l2, &why2), (lf, &whyf));
        // other rooms are not affected
        let (id2, m2) = room(&mut r, "E", real_lobby(4, t, 6));
        let (_, why) = r.choose_l(t + L_OPEN_MIN_US + 1, id2, &m2);
        assert!(why.contains("computed now"), "{}", why);
        // a fixed L is never a replay: nothing to bound
        let mut cfg = RelayConfig::lan();
        cfg.l_policy = LPolicy::Fixed(5);
        let mut f = Relay::new(cfg);
        let (fid, fm) = room(&mut f, "F", real_lobby(2, t, 7));
        for k in 0..3u64 {
            assert_eq!(f.choose_l(t + k, fid, &fm).0, 5);
        }
        assert!(f.rooms[&fid].l_open_last.is_none());
    }

    /// R1B-DOS-1 (3.5): the job row budget is checked on `l_rows_bound` before
    /// the input is built; the bound is never below the rows `l_input` builds.
    #[test]
    fn r1b_dos_1_rows_bound_covers_the_input_and_gates_the_build() {
        let mut r = relay(true);
        let t = 100_000_000u64;
        let (h1, hm) = room(&mut r, "H1", hostile_lobby(t));
        let (real, rm) = room(&mut r, "R", real_lobby(8, t, 4));
        for (id, members) in [(h1, &hm), (real, &rm)] {
            let built: usize = r.l_input(id, members, 60.0, false).series.iter().map(|s| s.len()).sum();
            let bound = r.l_rows_bound(id, members);
            assert!(bound >= built, "room {}: bound {} < rows {}", id, bound, built);
        }
        // a hostile room next to a job that already holds the budget is skipped without
        // building anything: it counts as asked and no job is recorded for it
        r.cfg.l_job_rows_max = 1_000;
        r.l_jobs_out.insert(real, 900);
        r.rooms.get_mut(&real).unwrap().started = false; // only H1 is due
        let jobs = r.take_l_jobs(t);
        assert!(jobs.is_empty());
        assert_eq!(r.rooms[&h1].last_l_job, t, "counted as asked");
        assert_eq!(r.l_jobs_out.len(), 1);
        // with nothing out, any one job fits alone, however large
        r.l_jobs_out.clear();
        let jobs = r.take_l_jobs(t + 10_000_000);
        assert_eq!(jobs.len(), 1);
        assert_eq!(rows(&jobs[0]), 8 * (5 * HIST_MAX + L_FILL_MAX as usize));
    }

    /// EQ-1 (3.5): a DS_OPEN inside the interval reuses the room's previous
    /// choice only for the same member list; another list reuses it only
    /// inside `L_OPEN_CHANGED_MIN_US`.
    #[test]
    fn eq_1_a_changed_member_list_is_chosen_again_after_2_s() {
        let mut r = relay(false);
        let t = 100_000_000u64;
        let (id, members) = room(&mut r, "Q", real_lobby(4, t, 5));
        let _ = r.choose_l(t, id, &members);
        assert_eq!(r.counters.auto_l_runs, 1);
        let mut fewer = members.clone();
        fewer.pop();
        // 1 s later, another list: still the reused choice
        let (_, why) = r.choose_l(t + 1_000_000, id, &fewer);
        assert!(why.contains("reused"), "{}", why);
        assert_eq!(r.counters.auto_l_runs, 1);
        // 3 s later: chosen again for the new list ...
        let (_, why) = r.choose_l(t + 3_000_000, id, &fewer);
        assert!(why.contains("computed now") && !why.contains("reused"), "{}", why);
        assert_eq!(r.counters.auto_l_runs, 2);
        // ... which is now the room's choice: the same list 5 s later reuses it
        let (_, why) = r.choose_l(t + 8_000_000, id, &fewer);
        assert!(why.contains("reused"), "{}", why);
        assert_eq!(r.counters.auto_l_runs, 2);
        // the same list as at the first choice 5 s after it would have reused it (R-1b unchanged)
        let (id2, m2) = room(&mut r, "Q2", real_lobby(4, t, 6));
        let _ = r.choose_l(t, id2, &m2);
        let (_, why) = r.choose_l(t + 5_000_000, id2, &m2);
        assert!(why.contains("reused"), "{}", why);
    }

    /// v3 (RR-4): the R-1, R-1b and R-1c bounds are RelayConfig fields whose
    /// defaults are the constants (so nothing changes by default), and a
    /// smaller value acts where the constant did.
    #[test]
    fn bounds_are_config_fields_with_the_constants_as_defaults() {
        for c in [RelayConfig::lan(), RelayConfig::dedicated()] {
            assert_eq!(
                (c.l_fill_max, c.l_replay_rows_max, c.l_job_rows_max, c.l_open_min_us),
                (L_FILL_MAX, L_REPLAY_ROWS_MAX, L_JOB_ROWS_MAX, L_OPEN_MIN_US)
            );
        }
        let t = 100_000_000u64;
        // l_fill_max: lost-datagram rows per member in l_input
        let mut r = relay(true);
        r.cfg.l_fill_max = 100;
        let (id, members) = room(&mut r, "F", vec![(0, vec![seg(t - 30_000_000, 2_000, 3_000, 30, 2_000)])]);
        let inp = r.l_input(id, &members, 60.0, false);
        assert_eq!(inp.series[0].iter().filter(|x| x.1.is_none()).count(), 3 * 29);
        // l_job_rows_max: a job alone always fits, a second one does not
        let mut r = relay(true);
        r.cfg.l_job_rows_max = 1_000;
        let (a, _) = room(&mut r, "A", real_lobby(2, t, 8));
        let (b, _) = room(&mut r, "B", real_lobby(2, t, 9));
        let jobs = r.take_l_jobs(t);
        assert_eq!(jobs.len(), 1, "{:?}", jobs.iter().map(|j| (j.room, rows(j))).collect::<Vec<_>>());
        assert!(rows(&jobs[0]) > 1_000 && (jobs[0].room == a || jobs[0].room == b));
        assert_eq!(jobs[0].replay_rows_max, L_REPLAY_ROWS_MAX);
        // l_replay_rows_max: the job carries it, the DS_OPEN path uses it
        let mut r = relay(false);
        r.cfg.l_replay_rows_max = 1_000;
        let (id, members) = room(&mut r, "R", real_lobby(2, t, 10));
        let (_, why) = r.choose_l(t, id, &members);
        assert!(why.contains("(R-1c, no replay)") && why.contains("> 1000"), "{}", why);
        let mut ra = relay(true);
        ra.cfg.l_replay_rows_max = 1_000;
        let (_, _) = room(&mut ra, "R", real_lobby(2, t, 10));
        let j = ra.take_l_jobs(t).remove(0);
        assert_eq!(j.replay_rows_max, 1_000);
        let (_, why) = compute_l_explained_max(&j.input, j.min, j.max, j.replay_rows_max);
        assert!(why.contains("(R-1c, no replay)"), "{}", why);
        assert_eq!(compute_l_explained(&j.input, j.min, j.max), compute_l_explained_max(&j.input, j.min, j.max, L_REPLAY_ROWS_MAX));
        // l_open_min_us: a DS_OPEN 2 s later is chosen again with a 1 s interval
        let mut r = relay(false);
        r.cfg.l_open_min_us = 1_000_000;
        let (id, members) = room(&mut r, "O", real_lobby(3, t, 11));
        let _ = r.choose_l(t, id, &members);
        let (_, why) = r.choose_l(t + 500_000, id, &members);
        assert!(why.contains("reused: one per 1 s, R-1b"), "{}", why);
        let _ = r.choose_l(t + 2_000_000, id, &members);
        assert_eq!(r.counters.auto_l_runs, 2);
    }
}

#[cfg(test)]
mod mem_bound_tests {
    //! R-1d: the per-seat automatic-L history and the R-lane memory stay
    //! bounded under the lobby's caps, and honest loads are unchanged.
    //! Every test drives the relay through its own internal API and state
    //! (no crafted network input).
    use super::*;

    const SECRET: &[u8] = b"r1d memtest";

    fn relay() -> Relay {
        let mut cfg = RelayConfig::dedicated();
        cfg.l_policy = LPolicy::auto(9);
        Relay::new_seeded(cfg, 1)
    }

    /// Insert a bare, validated live session (no handshake) so the
    /// history/R-lane bounds can be exercised directly.
    fn insert_session(r: &mut Relay, room: u32, slot: u8, sid: u64) {
        let t = Ticket::dev(SECRET, "M", slot);
        let keys = t.session_keys(sid);
        let link = Link::new(r.cfg.link.clone(), sid, keys.s2c, keys.c2s);
        let s = Session {
            id: sid,
            addr: "10.9.0.1:40000".parse().unwrap(),
            link,
            r_backlog: VecDeque::new(),
            r_backlog_bytes: 0,
            room,
            slot,
            role: role::CHILD,
            ticket_id: t.id,
            path: PathState {
                validated: true,
                challenge: None,
                sent_us: 0,
                tries: 0,
                bytes_in: 0,
                bytes_out: 0,
                prev_addr: None,
            },
            stalled: false,
            items: Vec::new(),
            violations: 0,
            ds: None,
            ds_drain: None,
            hist: VecDeque::new(),
            hist_prev: Vec::new(),
        };
        r.sessions.insert(sid, s);
    }

    fn hist_cap(r: &Relay, sid: u64) -> usize {
        r.sessions[&sid].hist.capacity()
    }
    fn hist_len(r: &Relay, sid: u64) -> usize {
        r.sessions[&sid].hist.len()
    }

    /// F1(a): trim-before-push keeps a full live history at HIST_MAX slots
    /// (256 KB), not the 512 KB the old push-then-trim overshot to; the
    /// retained entries are the newest HIST_MAX, exactly as before.
    #[test]
    fn full_history_keeps_one_hist_max_of_capacity() {
        let mut r = relay();
        insert_session(&mut r, 1, 0, 100);
        // over-fill well past 2 x HIST_MAX with strictly increasing seq,
        // clock frozen so the 65 s time-eviction never fires
        let now = 1_000u64;
        for seq in 1..=(2 * HIST_MAX as u32 + 5_000) {
            r.hist_push(now, 100, seq);
        }
        assert_eq!(hist_len(&r, 100), HIST_MAX);
        assert_eq!(
            hist_cap(&r, 100),
            HIST_MAX,
            "capacity must stay at HIST_MAX (256 KB), not double to 512 KB"
        );
        // newest HIST_MAX entries retained, oldest first
        let front = r.sessions[&100].hist.front().unwrap().1;
        let back = r.sessions[&100].hist.back().unwrap().1;
        assert_eq!(back, 2 * HIST_MAX as u32 + 5_000);
        assert_eq!(back - front, HIST_MAX as u32 - 1);
    }

    /// F1: an honest-sized history (far below HIST_MAX) is never trimmed or
    /// refused; identical entries to before the fix.
    #[test]
    fn honest_history_is_untouched() {
        let mut r = relay();
        insert_session(&mut r, 1, 0, 100);
        for seq in 1..=9_000u32 {
            r.hist_push(seq as u64 * 3_000, 100, seq);
        }
        assert_eq!(hist_len(&r, 100), 9_000);
        assert_eq!(r.counters.mem.hist_refused, 0);
    }

    /// F1(b): a dropped session parks only one history segment (was 4), and
    /// its live segment is shrunk to fit before parking.
    #[test]
    fn drop_session_parks_one_shrunk_segment() {
        let mut r = relay();
        let members: Vec<(Ticket, u8, u8)> =
            (0..8u8).map(|s| (Ticket::dev(SECRET, "M", s), s, if s == 0 { role::PARENT } else { role::CHILD })).collect();
        let id = r.open_room(1_000, "M", &members, 3_600_000_000, true);
        // four earlier parked segments + a full live one
        insert_session(&mut r, id, 1, 200);
        {
            let s = r.sessions.get_mut(&200).unwrap();
            for _ in 0..4 {
                let mut g: VecDeque<(u64, u32, u32)> = VecDeque::with_capacity(32_768);
                g.push_back((1_000, 1, 2_000));
                s.hist_prev.push(g);
            }
        }
        for seq in 1..=(2 * HIST_MAX as u32) {
            r.hist_push(1_000, 200, seq);
        }
        r.drop_session(2_000, 200, DropWhy::Left);
        let segs = &r.rooms[&id].slot_hist[1];
        assert_eq!(segs.len(), 1, "only the previous leg is parked");
        let g = &segs[0];
        // the parked (previously live) segment is shrunk: capacity ~ len
        assert!(g.capacity() <= g.len() + 8, "parked segment shrunk to fit: cap {} len {}", g.capacity(), g.len());
    }

    /// 3.5 VI-1: a session that ends with its own BYE (DropWhy::Left) reports `MemberLeft` just before its
    /// `MemberState` "gone"; a timeout (or any other drop) reports only the "gone".
    #[test]
    fn left_is_reported_before_gone_and_a_timeout_is_not_a_leave() {
        let mut r = relay();
        let members: Vec<(Ticket, u8, u8)> =
            (0..8u8).map(|s| (Ticket::dev(SECRET, "M", s), s, if s == 0 { role::PARENT } else { role::CHILD })).collect();
        let id = r.open_room(1_000, "M", &members, 3_600_000_000, true);
        insert_session(&mut r, id, 1, 200);
        insert_session(&mut r, id, 2, 201);
        let _ = r.take_events();
        r.drop_session(2_000, 200, DropWhy::Left);
        r.drop_session(2_100, 201, DropWhy::Timeout);
        let ev = r.take_events();
        let gone = |slot: u8| RelayEvent::MemberState { room: id, slot, state: "gone", rtt_ms: 0 };
        let pos = |e: &RelayEvent| ev.iter().position(|x| x == e);
        let left1 = RelayEvent::MemberLeft { room: id, slot: 1 };
        assert!(pos(&left1).is_some(), "{:?}", ev);
        assert!(pos(&left1) < pos(&gone(1)), "MemberLeft comes first: {:?}", ev);
        assert!(pos(&gone(1)).is_some() && pos(&gone(2)).is_some(), "{:?}", ev);
        assert!(pos(&RelayEvent::MemberLeft { room: id, slot: 2 }).is_none(), "a timeout is no leave: {:?}", ev);
    }

    /// F1 global budget: across many seats the total history capacity stays
    /// within `hist_bytes_max` (plus one segment of in-progress slack), and
    /// the refusal is counted.
    #[test]
    fn global_history_budget_holds() {
        let mut r = relay();
        r.cfg.hist_bytes_max = 3 * HIST_MAX * HIST_ENTRY_BYTES; // 3 segments
        for sid in 0..8u64 {
            insert_session(&mut r, 1, 0, 1_000 + sid);
            for seq in 1..=(HIST_MAX as u32 + 2_000) {
                r.hist_push(1_000, 1_000 + sid, seq);
            }
        }
        let total = r.hist_bytes();
        assert!(
            total <= r.cfg.hist_bytes_max + HIST_MAX * HIST_ENTRY_BYTES,
            "total history {} > budget {} + one segment",
            total,
            r.cfg.hist_bytes_max
        );
        assert!(r.counters.mem.hist_refused > 0, "the budget must have refused growth");
        // 8 seats would be 2 MB unbounded; the budget holds it near 768 KB
        assert!(total < 8 * HIST_MAX * HIST_ENTRY_BYTES);
    }

    /// F2: the per-session R-backlog byte cap defaults to 2 MiB (was 8).
    #[test]
    fn backlog_byte_cap_is_2_mib() {
        assert_eq!(RelayConfig::dedicated().r_backlog_max_bytes, 2 << 20);
        assert_eq!(RelayConfig::lan().r_backlog_max_bytes, 2 << 20);
    }

    /// F2/F3 global R-lane budget: when all sessions' R lanes together
    /// exceed `r_held_max`, the largest-backlog sessions are disconnected
    /// (QUEUE_CAP), largest first, until the rest holds <= 3/4 of the bound.
    #[test]
    fn global_r_held_evicts_largest_first() {
        let mut r = relay();
        r.cfg.r_held_max = 10_000_000; // 10 MB
        // five sessions with increasing backlog sizes
        let sizes = [1_000_000usize, 2_000_000, 3_000_000, 4_000_000, 5_000_000];
        for (i, &b) in sizes.iter().enumerate() {
            let sid = 300 + i as u64;
            insert_session(&mut r, 1, i as u8, sid);
            let s = r.sessions.get_mut(&sid).unwrap();
            s.r_backlog.push_back(Backlogged { rec: Record::Nop, tag: 0, sparse: false, origin: 0, len: b });
            s.r_backlog_bytes = b;
        }
        // total 15 MB > 10 MB
        r.r_held_check(1_000);
        let total: usize = r.sessions.values().map(Relay::r_held_of).sum();
        assert!(total <= r.cfg.r_held_max, "after eviction {} <= {}", total, r.cfg.r_held_max);
        assert!(total <= r.cfg.r_held_max / 4 * 3 + 2_000_000, "driven below the low-water mark");
        // the two largest (5 MB, 4 MB) are gone; the small ones stay
        assert!(!r.sessions.contains_key(&304));
        assert!(!r.sessions.contains_key(&303));
        assert!(r.sessions.contains_key(&300));
        assert!(r.sessions.contains_key(&301));
        assert!(r.counters.mem.r_held_drops >= 1);
        assert_eq!(r.counters.mem.r_held_drops, r.counters.sessions_violation);
    }

    /// F2/F3: honest R lanes (near-empty backlogs) never trip the global
    /// budget and nobody is disconnected.
    #[test]
    fn honest_r_held_disconnects_nobody() {
        let mut r = relay();
        for i in 0..8u64 {
            insert_session(&mut r, 1, i as u8, 400 + i);
            let s = r.sessions.get_mut(&(400 + i)).unwrap();
            // the largest honest backlog in all evidence: ~0.36 MB
            s.r_backlog.push_back(Backlogged { rec: Record::Nop, tag: 0, sparse: false, origin: 0, len: 360_000 });
            s.r_backlog_bytes = 360_000;
        }
        r.r_held_check(1_000);
        assert_eq!(r.sessions.len(), 8);
        assert_eq!(r.counters.mem.r_held_drops, 0);
    }

    /// F3 whole-process bound: a single hostile IP (16 authenticated seats,
    /// each a full history AND a maxed backlog) cannot exceed what the two
    /// global budgets allow together.
    #[test]
    fn one_hostile_ip_stays_within_the_budgets() {
        let mut r = relay();
        // 16 seats across 2 rooms, each with a full live history and a
        // backlog pinned at the per-session cap
        for room in 1..=2u32 {
            let members: Vec<(Ticket, u8, u8)> = (0..8u8)
                .map(|s| (Ticket::dev(SECRET, &format!("H{room}"), s), s, if s == 0 { role::PARENT } else { role::CHILD }))
                .collect();
            let id = r.open_room(1_000, &format!("H{room}"), &members, 3_600_000_000, true);
            for slot in 0..8u8 {
                let sid = (room as u64) << 20 | (slot as u64) << 12 | 1;
                insert_session(&mut r, id, slot, sid);
                for seq in 1..=(2 * HIST_MAX as u32) {
                    r.hist_push(1_000, sid, seq);
                }
                let s = r.sessions.get_mut(&sid).unwrap();
                let b = r.cfg.r_backlog_max_bytes;
                s.r_backlog.push_back(Backlogged { rec: Record::Nop, tag: 0, sparse: false, origin: 0, len: b });
                s.r_backlog_bytes = b;
            }
        }
        r.r_held_check(2_000);
        let hist = r.hist_bytes();
        let held: usize = r.sessions.values().map(Relay::r_held_of).sum();
        assert!(hist <= r.cfg.hist_bytes_max + HIST_MAX * HIST_ENTRY_BYTES, "hist {hist}");
        assert!(held <= r.cfg.r_held_max, "held {held}");
        // the two budgets together are well under the 300 MB MemoryMax, with
        // room for the ~145 MB R-1c L path
        assert!(hist + held < 150 << 20, "hist {hist} + held {held} must leave room for the L path under 300 MB");
    }

    /// v3 server30 (ruling 86): `--abuse off` drops the per-IP caps, so one
    /// source may hold every seat the lobby's GLOBAL caps allow (64 rooms x
    /// 8 seats = 512). The R-1d budgets are global and unchanged by the
    /// switch: every seat with a full live history and a backlog pinned at
    /// the per-session cap still ends within `hist_bytes_max` (+ one segment)
    /// and `r_held_max`.
    #[test]
    fn abuse_off_keeps_the_r1d_budgets_at_the_global_caps() {
        let mut cfg = RelayConfig::dedicated();
        cfg.l_policy = LPolicy::auto(9);
        let (d_hist, d_held, d_backlog) = (cfg.hist_bytes_max, cfg.r_held_max, cfg.r_backlog_max_bytes);
        let mut lc = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        let mut vc = crate::voice::hub::HubConfig::default();
        crate::abuse::permissive(&mut lc, &mut cfg, &mut vc);
        assert!(crate::abuse::is_permissive(&lc, &cfg, &vc));
        assert_eq!((cfg.hist_bytes_max, cfg.r_held_max, cfg.r_backlog_max_bytes), (d_hist, d_held, d_backlog));
        assert_eq!((lc.max_rooms, lc.max_conns), (64, 64), "the global caps the budgets are sized for");
        let mut r = Relay::new_seeded(cfg, 1);
        for room in 0..lc.max_rooms as u32 {
            let name = format!("A{room}");
            let members: Vec<(Ticket, u8, u8)> = (0..8u8)
                .map(|s| (Ticket::dev(SECRET, &name, s), s, if s == 0 { role::PARENT } else { role::CHILD }))
                .collect();
            let id = r.open_room(1_000, &name, &members, 3_600_000_000, true);
            for slot in 0..8u8 {
                let sid = (room as u64 + 1) << 20 | (slot as u64) << 12 | 1;
                insert_session(&mut r, id, slot, sid);
                for seq in 1..=(HIST_MAX as u32 + 64) {
                    r.hist_push(1_000, sid, seq);
                }
                let s = r.sessions.get_mut(&sid).unwrap();
                let b = r.cfg.r_backlog_max_bytes;
                s.r_backlog.push_back(Backlogged { rec: Record::Nop, tag: 0, sparse: false, origin: 0, len: b });
                s.r_backlog_bytes = b;
            }
        }
        r.r_held_check(2_000);
        let hist = r.hist_bytes();
        let held: usize = r.sessions.values().map(Relay::r_held_of).sum();
        assert!(hist <= r.cfg.hist_bytes_max + HIST_MAX * HIST_ENTRY_BYTES, "hist {hist}");
        assert!(held <= r.cfg.r_held_max, "held {held}");
        assert!(r.counters.mem.hist_refused > 0, "the history budget acted");
        assert!(r.counters.mem.r_held_drops > 0, "the R-lane budget acted");
        assert!(hist + held < 150 << 20, "hist {hist} + held {held} must leave room for the L path under 300 MB");
    }
}
