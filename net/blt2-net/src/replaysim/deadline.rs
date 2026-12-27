//! B15 (PLAN §8.1 ruling 103, "do not wait for a late player"): a
//! simulation of closing a DataSharing set at a deadline instead of waiting
//! for its last input. Stage 1 only (`docs/v31/w1_B15_design.md`): nothing
//! here is used by the relay; [`super::run`] and its results are unchanged.
//!
//! The model is [`super::run`]'s (every station steps on its own timer; a
//! Step consumes set g if it has arrived and sends input g, which lands in
//! set g + L; each link direction delivers in order), composed through the
//! real [`Sequencer`], with four additions:
//!
//! - **Close policy** ([`ClosePolicy`]): the relay closes set n at its
//!   deadline even if some inputs are missing. A deadline exists only once at
//!   least one real input of set n is there, so a room where nobody's input
//!   arrives waits (no empty or all-substitute set is ever composed).
//!   - `First`: the clock starts at the first input of n, deadline
//!     `first + delta`.
//!   - `Slack`: the deadline is the earliest *need-by* time among the
//!     stations that have delivered: station s, whose input of n arrived at
//!     `a_s`, consumes set n about `L*F` after it consumed the set that
//!     produced that input, so the set must leave the relay by
//!     `a_s + L*F - rtt_s` or s stalls. Closing then stalls nobody who is on
//!     time; whoever is still missing is late. (Never earlier than 1 ms
//!     after the first input, so inputs arriving together are all in.)
//! - **Substitute** ([`late_record`]): a missing input is replaced by the
//!   station's newest known real keys in a record built like a K1 statue's:
//!   its own last TP block and flag2, the RNG word
//!   of a real record of the same set, flag bits 1 (message) and 2 (start
//!   barrier) clear, no message. A station whose last record carries bit
//!   1/2 is not substituted (the set waits, as today); one whose last record
//!   touches is (C-DOKUNMA: the stylus held at its last point, as keys are
//!   held; `DeadlineCfg::touch_fill` false = the B15 rule). A station
//!   is substituted only while its newest real input received is at most
//!   `max_stale` inputs older than the one replaced: a station that keeps
//!   delivering, late, is replaced indefinitely with keys at most a few
//!   frames old (in effect a longer input delay for that player only); a
//!   silent one is replaced for `max_stale` sets, then the set waits as
//!   today (and K1 takes over after its 4.5 s).
//! - **Late inputs** that arrive after their set was closed are dropped; with
//!   [`Carry`] their hidden key *presses* are carried into the station's next
//!   record (a press is never lost; releases need no carry because the next
//!   real record shows the current state).
//! - **Client catch-up** ([`CatchupRule`]): a station that is late steps
//!   `catchup` times per frame while sets are queued (1.0 = today's client,
//!   one Step per F). `Behind`: it found at least L later sets queued when
//!   it consumed one (its own input for the set L ahead has already been
//!   replaced), until at most `catchup_stop` are queued. `Replaced`: also
//!   while its own record was replaced in one of its last L + 2 consumed
//!   sets and a later set is queued (the station consumes later than it
//!   could: a timer phase left late by an earlier delay). Either way a
//!   station only makes up frames it lost to its own stalls (`debt`, at most
//!   `debt_max_frames`), so it never runs ahead of its own clock, and
//!   stations that never stalled never step faster: their timers stay the
//!   room's clock (no ratchet towards a faster-than-real-time room).

use std::cmp::Ordering;
use std::collections::{BTreeMap, BinaryHeap};

use super::{frame_ms, DelayModel, Pacing, ReplayCfg};
use crate::dsseq::{Sequencer, K1_RECORD_LEN, K1_TP_RELEASED};
use crate::rng::{hash64, Rng};

/// DS key bits used by the metrics (PAD_Read order).
pub const KEY_A: u16 = 0x0001;
pub const KEY_B: u16 = 0x0002;
pub const KEY_MASK: u16 = crate::proto::wire::PARTY_KEY_MASK;

#[derive(Clone, Debug, PartialEq, serde::Serialize)]
pub enum ClosePolicy {
    /// Today's relay: a set waits for its last due input. With `catchup`
    /// 1.0 the ticks equal [`super::run`]'s bit for bit.
    Lockstep,
    /// The clock of set n starts at its first input: close at first + delta.
    First { delta_ms: f64 },
    /// Close at min over delivered stations of (a_s + L*F - rtt_est_s),
    /// plus `margin_ms`, never earlier than 1 ms after the first input.
    Slack { margin_ms: f64 },
}

/// What happens to the key presses of a dropped late input.
#[derive(Clone, Copy, Debug, PartialEq, Eq, serde::Serialize)]
pub enum Carry {
    /// Nothing: a press whose pressed inputs were all replaced is lost.
    Off,
    /// A hidden press is OR-ed into the station's next record (a one-record
    /// press when the key is already released). A press hidden behind a key
    /// the stream shows held (released and pressed again inside the gap) is
    /// lost.
    Press,
    /// As `Press`, and a press hidden behind a held key is shown as a
    /// one-record release followed by the press.
    Full,
}

/// How `Slack` estimates a station's RTT.
#[derive(Clone, Copy, Debug, PartialEq, serde::Serialize)]
pub enum RttEst {
    /// `rtt_est_ms`, fixed (the station's normal RTT).
    Static,
    /// The relay's link estimator (RFC 6298, `transport::rtt`): srtt +
    /// k * rttvar from a sample at every input that arrives. A station whose
    /// estimate is above L*F adds no need-by (its sets cannot reach it in
    /// time anyway; it is the late one).
    Smoothed { k: f64 },
}

/// When a late client runs its frames faster (module doc).
#[derive(Clone, Copy, Debug, PartialEq, Eq, serde::Serialize)]
pub enum CatchupRule {
    Behind,
    Replaced,
}

#[derive(Clone, Debug)]
pub struct DeadlineCfg {
    pub policy: ClosePolicy,
    /// Steps per frame while behind (1.0: today's client).
    pub catchup: f64,
    /// `Behind`: catch-up stops at this many queued sets (None: L - 2, at
    /// least 0).
    pub catchup_stop: Option<u64>,
    pub catchup_rule: CatchupRule,
    /// Catch-up makes up at most this many frames lost to stalls.
    pub debt_max_frames: f64,
    /// Debt a station starts with (frames: its timer phase is arbitrary at
    /// the DS open) and gains per frame besides its stalls (fraction of a
    /// frame: a speed-up bound like the pacer's 0.2 % audio nudge), so a
    /// timer phase that was late from the start can be made up too.
    pub debt_start_frames: f64,
    pub debt_leak: f64,
    /// A station is substituted for input i only while its newest real
    /// input received is i - max_stale or newer (none received yet: i <=
    /// max_stale); otherwise the set waits for it.
    pub max_stale: u64,
    pub carry: Carry,
    /// Substitutes use the newest real keys received (late inputs included);
    /// false: the keys of the last real record composed.
    pub fresh: bool,
    /// Per-station RTT estimate for `Slack` (ms); missing = 0.
    pub rtt_est_ms: Vec<f64>,
    /// `Slack`: the relay's RTT estimate of a station ([`RttEst`]).
    pub est: RttEst,
    /// Per-station real key streams by input index (cyclic); empty or
    /// missing = synthetic ([`synth_keys`]).
    pub keys: Vec<Vec<u16>>,
    pub key_seed: u64,
    /// Speed windows (s), like the relay's 10-s tick_ratio windows.
    pub window_s: f64,
    /// A real press counts as kept when the composed stream shows its edge
    /// within this many sets.
    pub press_window: u64,
    /// L26-INCELEME: the client sees a substitute only when it differs from
    /// the record it sent (layer C's `own_lag_bad`; B15 finding F2): with
    /// this on, rule `Replaced` arms only on substitutes whose keys differ
    /// from the station's own keys of that index. false = the B15 model
    /// (every substitute counts).
    pub visible_only: bool,
    /// L26-INCELEME: per-station clock error (ppm; positive = slower frame
    /// timer). Missing = 0 (the B15 model: perfect timers).
    pub clock_ppm: Vec<f64>,
    /// L26-INCELEME: per station, pace it like app20's `net_pace_frame`
    /// instead of an ideal timer ([`AudioPacer`]): the frame timer is
    /// trimmed by the audio queue (+-0.2 %), layer C's starve nudge, the
    /// low-water refill and the 8-period resync; the audio device drains at
    /// the station's clock (`clock_ppm` is then the device's error). Missing
    /// = false (the B15 model).
    pub audio: Vec<bool>,
    /// L26-INCELEME option "catch-up without audio surplus" (an app idea, not
    /// built): an early frame queues only the samples the device drains in
    /// its shortened period (the rest is dropped), so the audio-depth trim
    /// never takes the catch-up back. false = as built.
    pub early_audio_drop: bool,
    /// L26-FIX: model the client's session arming (app20 `net_late.h`
    /// `armed()`): the catch-up runs only once the station has seen a
    /// substitute of its own (a visible one with `visible_only`), or, with
    /// `lag_arm`, more than L sets queued. false = the B15 model (no gate).
    pub arm_gate: bool,
    /// L26-FIX option O2: arm on "more than L sets queued" (impossible in a
    /// lockstep room: the station's own input for set g + L + 1 is only sent
    /// when it consumes g + 1), and run early also while at least
    /// `lag_q = clamp(floor(L - srtt / F) + 2, 1, L)` sets are queued, `srtt`
    /// being the station's own RTT estimate (here: the relay's smoothed
    /// estimate of the same link). On time, a station holds at most
    /// `(L*F - rtt) / F` sets, so an on-time station never reaches `lag_q`
    /// (one set of margin for the jitter around `srtt`).
    pub lag_arm: bool,
    /// L26-FIX: while the O2 lag rule runs a station early, layer C's starve
    /// nudge (the +0.2 % slow-down) is not applied to it.
    pub lag_no_starve: bool,
    /// L26-FIX: sets added to the lag rule's `lag_q` (0 = the design; the
    /// alternatives -1, +1 are compared in docs/v35/L26-FIX.md).
    pub lag_margin: i64,
    /// L26-FIX: rule `Replaced` runs early only while at least this many
    /// sets are queued (0 or 1 = as built: one later set).
    pub catchup_min_q: u64,
    /// L26-FIX option O1: catch-up without audio surplus by time compression.
    /// An early frame adds `spf * (1 - 1/factor)` samples to a surplus `S`;
    /// every frame's block is shortened by `min(S, audio_compress * spf)`
    /// samples (a crossfaded cut in the app), and the audio-depth trim sees
    /// the queue minus `S`. 0.0 = off (as built).
    pub audio_compress: f64,
    /// NET-L (LCAP-5 / B15 F1): the `Slack` need-by uses `srtt + min(k *
    /// rttvar, var_cap_ms)` (the relay flag `--late-var-cap-ms`): a spiky
    /// station's inflated variance no longer pulls every deadline early.
    /// `f64::INFINITY` = as built.
    pub var_cap_ms: f64,
    /// NET-L variant: a station whose `k * rttvar` is above this adds no
    /// need-by at all. `f64::INFINITY` = as built.
    pub need_skip_var_ms: f64,
    /// L26-YASTIK-SES (ruling 215): the catch-up's cushion, sets kept in hand
    /// (app20 `net_late.h` `Cushion`). `Off` = L26-FIX (`lag_margin` shifts
    /// lag_q only).
    pub cushion: CushionMode,
    /// L26-YASTIK-SES (rulings 223 / 224): the surplus leaves by the skip
    /// planner (app20 `SkipPlanner`: cuts of at most 40 ms, one planned cut
    /// per 250 ms once 60 ms have built up, a forced cut before the cap)
    /// instead of `audio_compress`.
    pub audio_skip: bool,
    /// L26-YASTIK-SES: `(station, at_ms, frames)`: that station's sets that
    /// would arrive in `[at, at + frames * F)` are held to its end (a burst
    /// that leaves it `frames` sets behind); the time it takes to get back to
    /// its usual queue is `StationOut::catchup_ms`.
    pub pause: Option<(usize, f64, u64)>,
    /// C-DOKUNMA: per-station touch streams by input index (cyclic; true =
    /// the stylus is down, the record's TP block touches at a point that
    /// moves with the input index: a drag); empty or missing = never.
    pub touch: Vec<Vec<bool>>,
    /// C-DOKUNMA (owner decision P5): a station whose last real record
    /// touches is substituted (the relay since C-DOKUNMA). false = the B15
    /// rule (it is refused and the set waits).
    pub touch_fill: bool,
}

/// L26-YASTIK-SES: the cushion of the catch-up (sets kept in hand).
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum CushionMode {
    Off,
    Fixed(i64),
    Adaptive(CushionParams),
}

/// The dynamic cushion's constants (app20 `net_late.h`: kJitN, kCushT1Ms,
/// kCushT2Ms, kCushHyst, kCushReleaseS).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct CushionParams {
    pub n: usize,
    pub t1_ms: f64,
    pub t2_ms: f64,
    /// KUCUK-2 (ruling 243): the thresholds of the optional levels +3 / +4 and
    /// the highest level in force (2 = the app's default and the only value
    /// before; 4 = Gelişmiş's "4 kare"; KUCUK-3: 1 = "1 kare", 0 = "0 (kapalı)").
    /// With `max: 2` they are never read; a value outside {0, 1, 2, 4} is 2,
    /// as in the app (`cushion_max_of`).
    pub t3_ms: f64,
    pub t4_ms: f64,
    pub max: i64,
    pub hyst: f64,
    pub release_s: f64,
    /// the spread's quantile pair: p(q) .. p(1 - q) of each half window
    pub q: f64,
}

impl CushionParams {
    pub const APP: CushionParams = CushionParams {
        n: 60,
        t1_ms: 22.0,
        t2_ms: 35.0,
        t3_ms: 50.0,
        t4_ms: 65.0,
        max: 2,
        hyst: 0.8,
        release_s: 10.0,
        q: 0.25,
    };
}

/// The skip planner's constants (app20 `net_late.h` kSkip*), in samples.
pub mod skip {
    pub const MAX: f64 = 1309.0;
    pub const MIN: f64 = 327.0;
    pub const FADE: f64 = 96.0;
    pub const SEARCH: f64 = 655.0;
    pub const WINDOW: f64 = 4096.0;
    pub const SPACING: f64 = 8182.0;
    pub const RESIDUAL_WAIT: f64 = 49092.0;
    pub const HOLD_BELOW: f64 = 256.0;
    pub const CAP_GUARD: f64 = 256.0;
}

/// The jitter estimator of `Cushion` (app20 `net_late.h`): p75 - p25 of the
/// arrival offsets in each half of the window, the smaller half.
fn cushion_spread(v: &std::collections::VecDeque<f64>, n: usize, q: f64) -> f64 {
    let half = |from: usize, cnt: usize| -> f64 {
        let mut w: Vec<f64> = v.iter().skip(from).take(cnt).copied().collect();
        w.sort_by(|a, b| a.partial_cmp(b).unwrap());
        let k = (cnt as f64 * q) as usize;
        let lo = k;
        let hi = cnt - 1 - k;
        w[hi] - w[lo]
    };
    let h = n / 2;
    if v.len() < h {
        0.0
    } else if v.len() < n {
        half(v.len() - h, h)
    } else {
        half(0, h).min(half(h, h))
    }
}

/// L26-INCELEME: the audio-led frame pacer of a relay station (app20
/// `session/emu_session.cpp` `drain_audio` + `net_pace_frame`, layer C
/// `nds_wm_ds_pace_nudge`), in samples of the SPU's 32728 Hz output.
pub mod audio_pacer {
    /// `kAudioFrequency` (33513982 / 1024)
    pub const HZ: f64 = 33_513_982.0 / 1024.0;
    /// `kAudioQueueFrames`: the steady-state target (and the pace floor)
    pub const TARGET: f64 = 2048.0;
    /// `drain_audio`: a net-paced station drops blocks above floor + 4096
    pub const SLACK: f64 = 4096.0;
    /// `net_pace_frame`: below this the next frame starts now (refill)
    pub const LOW_WATER: f64 = 0.625 * TARGET;
    /// `kNetCatchupPeriods` (resync after this many late periods)
    pub const RESYNC_PERIODS: f64 = 8.0;
    /// the emulation of one frame before the pacer runs (ms; a fast Mac)
    pub const EMU_MS: f64 = 2.0;
}

impl DeadlineCfg {
    /// Today's relay and client.
    pub fn lockstep() -> Self {
        DeadlineCfg {
            policy: ClosePolicy::Lockstep,
            catchup: 1.0,
            catchup_stop: None,
            catchup_rule: CatchupRule::Replaced,
            debt_max_frames: 60.0,
            debt_start_frames: 0.0,
            debt_leak: 0.0,
            max_stale: 0,
            carry: Carry::Off,
            fresh: true,
            rtt_est_ms: Vec::new(),
            est: RttEst::Static,
            keys: Vec::new(),
            key_seed: 1,
            window_s: 10.0,
            press_window: 60,
            visible_only: false,
            clock_ppm: Vec::new(),
            audio: Vec::new(),
            early_audio_drop: false,
            arm_gate: false,
            lag_arm: false,
            lag_no_starve: false,
            lag_margin: 0,
            catchup_min_q: 1,
            audio_compress: 0.0,
            var_cap_ms: f64::INFINITY,
            need_skip_var_ms: f64::INFINITY,
            cushion: CushionMode::Off,
            audio_skip: false,
            pause: None,
            touch: Vec::new(),
            touch_fill: true,
        }
    }

    /// The design's recommendation (`docs/v31/w1_B15_design.md`): Slack at
    /// -5 ms on the relay's srtt + 2 rttvar, catch-up 2x on `Replaced` with
    /// a start debt of 2 frames, staleness 30, full carry, fresh keys. `rtt_est_ms` is kept for
    /// [`RttEst::Static`] runs.
    pub fn recommended(rtt_est_ms: Vec<f64>) -> Self {
        DeadlineCfg {
            policy: ClosePolicy::Slack { margin_ms: -5.0 },
            est: RttEst::Smoothed { k: 2.0 },
            catchup: 2.0,
            catchup_stop: None,
            catchup_rule: CatchupRule::Replaced,
            max_stale: 30,
            carry: Carry::Full,
            rtt_est_ms,
            debt_start_frames: 2.0,
            ..DeadlineCfg::lockstep()
        }
    }
}

#[derive(Clone, Debug, Default, serde::Serialize)]
pub struct StationOut {
    pub ticks: u64,
    /// ticks / frames of the run (1.0 = real time)
    pub speed: f64,
    /// per window: min, 10th percentile, fraction of windows below 0.98
    pub win_min: f64,
    pub win_p10: f64,
    pub win_below98: f64,
    /// inputs replaced by a substitute, and per minute
    pub substituted: u64,
    pub subst_per_min: f64,
    /// real inputs that arrived after their set was closed
    pub late_dropped: u64,
    /// age of the keys a substitute used (inputs between the newest real
    /// input received and the one replaced): the player's extra input
    /// delay while replaced, mean and max
    pub subst_age_mean: f64,
    pub subst_age_max: u64,
    /// runs of consecutive substituted inputs: count, mean and longest
    /// (inputs)
    pub subst_runs: u64,
    pub subst_run_mean: f64,
    pub subst_run_max: u64,
    pub stall_frames: u64,
    /// longest run of frames without a set (the visible freeze)
    pub longest_freeze: u64,
    /// "behind" episodes (L or more later sets queued at a Step): count,
    /// mean and longest duration (ms), fraction of the run
    pub behind_episodes: u64,
    pub behind_ms_mean: f64,
    pub behind_ms_max: f64,
    pub behind_frac: f64,
    pub max_queue: u64,
    /// real press edges, and those the composed stream never showed
    pub presses_a: u64,
    pub lost_a: u64,
    pub presses_all: u64,
    pub lost_all: u64,
    /// A presses whose every pressed input was replaced (lost without carry)
    pub hidden_a: u64,
    /// composed press edges matching no real press (must stay 0)
    pub spurious_all: u64,
    /// mean delay (sets) of the kept A presses
    pub a_delay_mean: f64,
    /// composed records whose keys differ from the real input's
    pub key_mismatch: u64,
    /// L26-INCELEME: substitutes whose keys differ from the station's own
    /// keys of that index (what layer C counts as own_lag_bad)
    pub subst_visible: u64,
    /// substitute key age (inputs), histogram by age (the last bucket: 40+)
    pub sub_age_hist: Vec<u64>,
    /// how late each substituted real input reached the relay after its set
    /// was composed (ms)
    #[serde(skip)]
    pub late_ms: Vec<f64>,
    /// catch-up: early frames, episodes (runs of consecutive early frames),
    /// the longest run
    pub early_frames: u64,
    pub early_episodes: u64,
    pub early_run_max: u64,
    /// ticks per whole second of the run (speed ratio per second x 59.83)
    #[serde(skip)]
    pub sec_ticks: Vec<u32>,
    /// audio pacer only: frames whose samples were dropped (queue above
    /// target + slack: an audible skip), underruns (the device found the
    /// queue empty), the deepest queue (samples), the mean pacer trim
    pub audio_dropped_frames: u64,
    pub audio_drop_runs: u64,
    pub audio_underruns: u64,
    pub audio_q_max: f64,
    pub nudge_mean: f64,
    /// L26-FIX (audio pacer only): the queue depth after each frame's push,
    /// histogram in buckets of 64 samples (the last bucket: 8192 and more)
    pub audio_q_hist: Vec<u64>,
    /// L26-FIX: samples removed by time compression (`audio_compress`)
    pub audio_compressed: f64,
    /// L26-FIX: the frame (tick index) at which the arm gate opened (None: never)
    pub armed_at: Option<u64>,
    /// L26-YASTIK-SES: skip planner cuts, of them forced, samples removed;
    /// time share at cushion 0 / 1 / 2 while armed; level changes; time
    /// (ms) to get back to the usual queue after `pause` (None: no pause or
    /// never)
    pub skip_cuts: u64,
    pub skip_forced: u64,
    pub skip_frames: f64,
    pub cushion_share: [f64; 5],
    pub cushion_changes: u64,
    pub catchup_ms: Option<f64>,
    /// L26-FIX O1: blocks shortened by time compression (each one a cut)
    pub compress_blocks: u64,
    /// L26-YASTIK-SES: the jitter estimate J at every armed poll, in
    /// buckets of 4 ms (the last: 120 ms and more)
    pub jit_hist: Vec<u64>,
    /// NET-L: substitutes of this station per `window_s` window (by the
    /// composition time; B9's "replaced" evidence)
    #[serde(skip)]
    pub win_subst: Vec<u32>,
}

#[derive(Clone, Debug, serde::Serialize)]
pub struct DeadlineResult {
    pub l: u32,
    pub n: usize,
    pub frames: f64,
    pub policy: ClosePolicy,
    pub carry: Carry,
    pub catchup: f64,
    pub est: RttEst,
    /// composed sets per frame over the run, and per window
    pub relay_speed: f64,
    pub relay_win_min: f64,
    pub relay_win_p10: f64,
    pub stations: Vec<StationOut>,
    pub sets_composed: u64,
    /// sets closed at their deadline (at least one substitute)
    pub sets_by_deadline: u64,
    /// deadlines that passed while a missing station was too stale (or not
    /// substitutable): the set waited
    pub cap_waits: u64,
    /// sets composed with no real input (must stay 0: the room waits)
    pub all_substitute_sets: u64,
    /// substitutes whose RNG word differs from the set's (must stay 0)
    pub subst_seed_bad: u64,
    pub seq_asserts: u64,
    pub seq_errors: u64,
    /// v3.1 B10 (`examples/lcap_rec.rs`): per `window_s` window, the sets
    /// composed per frame (the relay's tick ratio without its pause rules),
    /// and per station and window the room's wait it caused by the relay's
    /// SLOWLOG blame rule (`relay::slowlog::WinAcc::credit`, ms)
    #[serde(skip)]
    pub relay_wins: Vec<f64>,
    #[serde(skip)]
    pub blame_ms: Vec<Vec<f64>>,
    /// per station: its waits above one and above three DS frames
    #[serde(skip)]
    pub blame_w1w3: Vec<(u32, u32)>,
}

/// The RNG word every station's record of set `n` carries in the model
/// (equal across stations, as the host RNG check requires).
pub fn seed_of(n: u64) -> u32 {
    hash64(&n.to_le_bytes()) as u32
}

/// The model's real record of station `aid` for set `n`: an idle DS (TP
/// released, flag 0x09) with `keys`, the member set in flag2 on aid 0 and
/// the set's RNG word -- the shape of every battle record in the 6 Nov
/// replay (flag 0x09 in all 28,795 battle sets per player).
pub fn model_record(aid: u8, members: u16, n: u64, keys: u16) -> [u8; K1_RECORD_LEN] {
    let mut r = [0u8; K1_RECORD_LEN];
    r[0..8].copy_from_slice(&K1_TP_RELEASED);
    r[0x08..0x0A].copy_from_slice(&(keys & KEY_MASK).to_le_bytes());
    r[0x0A] = 0x09;
    r[0x0B] = if aid == 0 { (members as u8) | 1 } else { 0 };
    r[0x0C..0x10].copy_from_slice(&seed_of(n).to_le_bytes());
    r
}

/// A record may stand in for a late station's next one only when it asks
/// nothing of the game that a repeat could invent: no message (flag bit 1),
/// no start barrier / RNG-sync (bit 2). C-DOKUNMA (P5): a touching record
/// is repeatable too (the stylus held at its last point).
pub fn substitutable(last: &[u8]) -> bool {
    last.len() >= K1_RECORD_LEN && last[0x0A] & 0x06 == 0
}

/// The B15 rule before C-DOKUNMA: [`substitutable`] and not touching
/// (+0x04 with the TP block written, flag bit 0).
pub fn substitutable_b15(last: &[u8]) -> bool {
    substitutable(last) && {
        let touch = u16::from_le_bytes([last[0x04], last[0x05]]);
        last[0x0A] & 0x01 == 0 || touch == 0
    }
}

/// C-DOKUNMA: `r` (a model record of input `i`) with the stylus down at a
/// point that moves with `i` (a drag): TP {x, y, touch 1, validity 0}.
pub fn touch_record(mut r: [u8; K1_RECORD_LEN], i: u64) -> [u8; K1_RECORD_LEN] {
    let x = 16 + (i % 224) as u16;
    let y = 16 + ((i / 7) % 160) as u16;
    r[0..2].copy_from_slice(&x.to_le_bytes());
    r[2..4].copy_from_slice(&y.to_le_bytes());
    r[4..8].copy_from_slice(&[1, 0, 0, 0]);
    r
}

/// A set may be closed with substitutes only when none of its real records
/// carries a message (flag bit 1): every station sends its messages on the
/// same tick, so the late one's record would carry one
/// too and must not be replaced.
pub fn set_allows_substitute(real: &[&[u8]]) -> bool {
    real.iter().all(|r| r.len() >= K1_RECORD_LEN && r[0x0A] & 0x02 == 0)
}

/// The substitute of a late station's record: its last real record's TP
/// block and flag2, `keys`, flag 0x08 | its bit 0, the RNG word of
/// `seed_src` (a real record of the same set), no message. None when `last`
/// is not [`substitutable`].
pub fn late_record(last: &[u8], seed_src: &[u8], keys: u16) -> Option<Vec<u8>> {
    if !substitutable(last) || seed_src.len() < K1_RECORD_LEN {
        return None;
    }
    let mut r = vec![0u8; K1_RECORD_LEN];
    r[0..8].copy_from_slice(&last[0..8]);
    r[0x08..0x0A].copy_from_slice(&(keys & KEY_MASK).to_le_bytes());
    r[0x0A] = 0x08 | (last[0x0A] & 0x01);
    r[0x0B] = last[0x0B];
    r[0x0C..0x10].copy_from_slice(&seed_src[0x0C..0x10]);
    Some(r)
}

/// The keys of the next record of a station (`base`: real or substitute
/// keys) after the carry of its hidden presses (`pending`), given the keys
/// of its previous record (`last`). A press the record shows (natural or
/// carried) leaves `pending`.
pub fn apply_carry(carry: Carry, base: u16, last: u16, pending: &mut u16) -> u16 {
    let mut k = base;
    match carry {
        Carry::Off => *pending = 0,
        Carry::Press => {
            k |= *pending & !last;
            *pending = 0;
        }
        Carry::Full => {
            k |= *pending & !last;
            // shown held: a release now, the press with the next record
            let hold = *pending & last;
            k &= !hold;
            *pending = hold;
        }
    }
    *pending &= !(k & !last);
    k
}

/// A synthetic key stream (one u16 per input) shaped like the 6 Nov replay
/// (4 players, 28,565 battle sets): A presses ~15/min lasting 2-9 frames
/// (mode 7), a direction held in runs of ~0.6 s, B ~2/min.
pub fn synth_keys(rng: &mut Rng, len: usize) -> Vec<u16> {
    let mut v = vec![0u16; len];
    let dirs = [0u16, 0x10, 0x20, 0x40, 0x80];
    let mut i = 0usize;
    while i < len {
        let d = dirs[rng.below(dirs.len() as u64) as usize];
        let run = 1 + rng.exp(36.0) as usize;
        for k in v.iter_mut().skip(i).take(run) {
            *k |= d;
        }
        i += run;
    }
    // A run lengths of the late player of the 6 Nov replay (frames, weight)
    const A_RUNS: [(usize, u64); 8] = [(2, 3), (3, 7), (4, 5), (5, 16), (6, 16), (7, 34), (8, 17), (9, 4)];
    let total: u64 = A_RUNS.iter().map(|x| x.1).sum();
    let press = |v: &mut Vec<u16>, rate_frames: f64, bit: u16, rng: &mut Rng, runs: &[(usize, u64)], total: u64| {
        let mut t = 0.0;
        loop {
            t += rng.exp(rate_frames);
            let i = t as usize;
            if i >= v.len() {
                break;
            }
            let mut pick = rng.below(total);
            let mut d = runs[runs.len() - 1].0;
            for &(len, w) in runs {
                if pick < w {
                    d = len;
                    break;
                }
                pick -= w;
            }
            for k in v.iter_mut().skip(i).take(d) {
                *k |= bit;
            }
        }
    };
    press(&mut v, 239.0, KEY_A, rng, &A_RUNS, total);
    press(&mut v, 1800.0, KEY_B, rng, &[(3, 1), (4, 1), (5, 1), (6, 1)], 4);
    v
}

/// One direction of a Wi-Fi link with episodic delay clusters: base +
/// exponential jitter, plus `extra` while t is inside a cluster
/// (`sched`: sorted, non-overlapping (t0, t1, extra) in ms of RTT, of which
/// this direction carries `frac`).
pub struct SpikyLink {
    base: f64,
    jit: f64,
    frac: f64,
    sched: Vec<(f64, f64, f64)>,
    last: f64,
    rng: Rng,
}

/// The cluster schedule of [`SpikyLink`].
#[derive(Clone, Debug, serde::Serialize)]
pub struct SpikeProfile {
    /// bad windows: `window_s` long every `period_s`, the first at `phase_s`
    /// (window_s >= period_s: always bad)
    pub period_s: f64,
    pub window_s: f64,
    pub phase_s: f64,
    /// inside a bad window: clusters lasting uniform `cluster_s`, separated
    /// by exponential gaps of mean `gap_s`, extra RTT uniform `extra_ms`
    pub cluster_s: (f64, f64),
    pub gap_s: f64,
    pub extra_ms: (f64, f64),
}

impl SpikeProfile {
    pub fn schedule(&self, rng: &mut Rng, horizon_ms: f64) -> Vec<(f64, f64, f64)> {
        let mut out = Vec::new();
        let period = self.period_s * 1000.0;
        let window = self.window_s.min(self.period_s) * 1000.0;
        let mut w0 = self.phase_s * 1000.0 - period;
        while w0 < horizon_ms {
            let (a, b) = (w0.max(0.0), (w0 + window).min(horizon_ms));
            let mut t = a + rng.exp(self.gap_s * 1000.0);
            while t < b {
                let d = rng.uniform(self.cluster_s.0, self.cluster_s.1) * 1000.0;
                let e = rng.uniform(self.extra_ms.0, self.extra_ms.1);
                let t1 = (t + d).min(b);
                out.push((t, t1, e));
                t = t1 + rng.exp(self.gap_s * 1000.0);
            }
            w0 += period;
        }
        out
    }
}

impl SpikyLink {
    pub fn new(rng: &mut Rng, base: f64, jit: f64, sched: Vec<(f64, f64, f64)>, frac: f64) -> Self {
        SpikyLink {
            base,
            jit,
            frac,
            sched,
            last: 0.0,
            rng: Rng::new(rng.next_u64()),
        }
    }

    fn extra(&self, t: f64) -> f64 {
        let i = self.sched.partition_point(|x| x.0 <= t);
        if i > 0 {
            let (t0, t1, e) = self.sched[i - 1];
            if t0 <= t && t < t1 {
                return e * self.frac;
            }
        }
        0.0
    }

    fn raw(&mut self, t: f64) -> f64 {
        t + self.base + if self.jit > 0.0 { self.rng.exp(self.jit) } else { 0.0 } + self.extra(t)
    }
}

impl DelayModel for SpikyLink {
    fn arrival(&mut self, t: f64) -> f64 {
        let a = self.raw(t).max(self.last);
        self.last = a;
        a
    }
    fn sample_delay(&mut self, t: f64) -> f64 {
        self.raw(t) - t
    }
}

#[derive(PartialEq)]
struct Ev {
    t: f64,
    seq: u64,
    kind: EvKind,
}

#[derive(PartialEq)]
enum EvKind {
    /// station, step count since its timer anchor
    Step(usize, u64),
    Input(usize, u64),
    Close(u64),
}

impl Eq for Ev {}
impl PartialOrd for Ev {
    fn partial_cmp(&self, o: &Self) -> Option<Ordering> {
        Some(self.cmp(o))
    }
}
impl Ord for Ev {
    fn cmp(&self, o: &Self) -> Ordering {
        o.t.partial_cmp(&self.t).unwrap_or(Ordering::Equal).then(o.seq.cmp(&self.seq))
    }
}

/// A set that has some of its inputs.
struct OpenSet {
    arrived: u16,
    first_t: f64,
    need: f64,
    dl: f64,
    seed_src: [u8; K1_RECORD_LEN],
    capped: bool,
}

struct St {
    g: u64,
    anchor: f64,
    catching: bool,
    /// the last consumed set that held a substitute of this station's
    last_sub: Option<u64>,
    /// frames lost to stalls and not made up yet (ms)
    debt: f64,
    /// RttEst::Smoothed: srtt, rttvar (ms), samples
    srtt: f64,
    rttvar: f64,
    rtt_n: u64,
    ticks: u64,
    tick_t: Vec<f64>,
    run_len: u64,
    stall_frames: u64,
    longest: u64,
    behind_since: Option<f64>,
    behind: Vec<f64>,
    max_queue: u64,
    /// keys / bytes of the last record given to the sequencer
    last_keys: u16,
    last_real: [u8; K1_RECORD_LEN],
    last_real_keys: u16,
    /// newest real input received (index, keys)
    known: Option<(u64, u16)>,
    pending: u16,
    sub_age: Vec<u64>,
    win_subst: Vec<u32>,
    substituted: u64,
    late: u64,
    subst: Vec<bool>,
    composed: Vec<u16>,
    // L26-INCELEME
    subst_visible: u64,
    late_ms: Vec<f64>,
    early_frames: u64,
    early_run: u64,
    early_episodes: u64,
    early_run_max: u64,
    // audio pacer (L26-INCELEME)
    due: f64,
    aq: f64,
    aq_t: f64,
    aq_avg: f64,
    starve: f64,
    a_drop: u64,
    a_drop_runs: u64,
    a_dropping: bool,
    a_under: u64,
    a_qmax: f64,
    nudge_sum: f64,
    nudge_n: u64,
    // L26-FIX
    armed: Option<u64>,
    over_from: Option<u64>,
    lag_early: bool,
    surplus: f64,
    a_comp: f64,
    aq_hist: Vec<u64>,
    // L26-YASTIK-SES
    offs: std::collections::VecDeque<f64>,
    rx_fed: usize,
    cush: i64,
    calm_since: f64,
    cush_t: [f64; 5],
    cush_last_t: f64,
    cush_changes: u64,
    skip_since: f64,
    skip_cuts: u64,
    skip_forced: u64,
    skip_frames: f64,
    q_before: Vec<u64>,
    catchup_ms: Option<f64>,
    comp_n: u64,
    jit_hist: Vec<u64>,
}

fn window_stats(times: &[f64], end_ms: f64, win_ms: f64, f: f64) -> (f64, f64, f64) {
    let nw = (end_ms / win_ms).floor() as usize;
    if nw == 0 {
        return (1.0, 1.0, 0.0);
    }
    let mut cnt = vec![0u64; nw];
    for &t in times {
        let w = (t / win_ms) as usize;
        if w < nw {
            cnt[w] += 1;
        }
    }
    let mut r: Vec<f64> = cnt.iter().map(|&c| c as f64 / (win_ms / f)).collect();
    r.sort_by(|a, b| a.partial_cmp(b).unwrap_or(Ordering::Equal));
    let below = r.iter().filter(|x| **x < 0.98).count() as f64 / nw as f64;
    (r[0], r[((nw - 1) as f64 * 0.1).floor() as usize], below)
}

/// Press edges of `bit` in a key stream: indices i with bit set at i and
/// clear at i - 1 (clear before the stream).
fn edges(v: &[u16], bit: u16) -> Vec<u64> {
    let mut out = Vec::new();
    let mut prev = false;
    for (i, &k) in v.iter().enumerate() {
        let on = k & bit != 0;
        if on && !prev {
            out.push(i as u64);
        }
        prev = on;
    }
    out
}

/// Greedy in-order matching of real press edges to composed ones (indices
/// in input space) within `w`: (kept, lost, spurious, total delay of kept).
fn match_edges(real: &[u64], comp: &[u64], w: u64) -> (u64, u64, u64, u64) {
    let (mut j, mut kept, mut lost, mut delay) = (0usize, 0u64, 0u64, 0u64);
    let mut used = vec![false; comp.len()];
    for &i in real {
        while j < comp.len() && comp[j] < i {
            j += 1;
        }
        if j < comp.len() && comp[j] <= i + w {
            used[j] = true;
            kept += 1;
            delay += comp[j] - i;
            j += 1;
        } else {
            lost += 1;
        }
    }
    let spurious = used.iter().filter(|u| !**u).count() as u64;
    (kept, lost, spurious, delay)
}

/// Run one replay with a [`DeadlineCfg`]. `cfg.delta_ms` is not used.
pub fn run_deadline(
    cfg: &ReplayCfg,
    dc: &DeadlineCfg,
    ups: &mut [Box<dyn DelayModel>],
    downs: &mut [Box<dyn DelayModel>],
) -> DeadlineResult {
    let n = cfg.n;
    assert!(n >= 1 && n <= 8 && ups.len() == n && downs.len() == n);
    let f = frame_ms();
    let l = cfg.l;
    let lu = l as u64;
    let lf = l as f64 * f;
    let mut rng = Rng::derive(cfg.seed, 0x5eed);
    let phase: Vec<f64> = match &cfg.phases {
        Some(p) => p.clone(),
        None => (0..n).map(|_| rng.uniform(0.0, 2.0 * f)).collect(),
    };
    // L26-INCELEME: a station's own frame period (its clock error; 0 = F)
    let fs: Vec<f64> = (0..n).map(|s| f * (1.0 + dc.clock_ppm.get(s).copied().unwrap_or(0.0) * 1e-6)).collect();
    let step_time = |anchor: f64, k: u64, f: f64| -> f64 {
        match cfg.pacing {
            Pacing::Even => anchor + k as f64 * f,
            Pacing::Paired => anchor + (k / 2) as f64 * 2.0 * f + (k % 2) as f64 * 1.5,
        }
    };
    let end = cfg.seconds * 1000.0;
    let klen = (cfg.seconds * crate::DS_FRAME_HZ * 1.2) as usize + 64;
    let streams: Vec<Vec<u16>> = (0..n)
        .map(|s| match dc.keys.get(s) {
            Some(v) if !v.is_empty() => v.clone(),
            _ => synth_keys(&mut Rng::derive(dc.key_seed, s as u64 + 1), klen),
        })
        .collect();
    let key = |s: usize, i: u64| -> u16 { streams[s][(i % streams[s].len() as u64) as usize] & KEY_MASK };
    let touching = |s: usize, i: u64| -> bool {
        match dc.touch.get(s) {
            Some(v) if !v.is_empty() => v[(i % v.len() as u64) as usize],
            _ => false,
        }
    };
    let can_sub = |r: &[u8]| if dc.touch_fill { substitutable(r) } else { substitutable_b15(r) };
    let stop_at = dc.catchup_stop.unwrap_or(lu.saturating_sub(2));
    let deadline_on = dc.policy != ClosePolicy::Lockstep;
    let aids: Vec<u8> = (0..n as u8).collect();
    let members: u16 = (1u16 << n) - 1;
    let (mut seq, _start) = Sequencer::open(l, members, K1_RECORD_LEN, &aids, false);
    let idle = model_record(1, members, 0, 0);
    let mut arrival: Vec<Vec<f64>> = vec![vec![0.0; l as usize]; n];
    let mut st: Vec<St> = (0..n)
        .map(|s| St {
            g: 0,
            anchor: phase[s],
            catching: false,
            last_sub: None,
            debt: dc.debt_start_frames * f,
            srtt: 0.0,
            rttvar: 0.0,
            rtt_n: 0,
            ticks: 0,
            tick_t: Vec::new(),
            run_len: 0,
            stall_frames: 0,
            longest: 0,
            behind_since: None,
            behind: Vec::new(),
            max_queue: 0,
            last_keys: 0,
            last_real: if s == 0 { model_record(0, members, 0, 0) } else { idle },
            last_real_keys: 0,
            known: None,
            pending: 0,
            sub_age: Vec::new(),
            win_subst: Vec::new(),
            substituted: 0,
            late: 0,
            subst: Vec::new(),
            composed: Vec::new(),
            subst_visible: 0,
            late_ms: Vec::new(),
            early_frames: 0,
            early_run: 0,
            early_episodes: 0,
            early_run_max: 0,
            due: phase[s],
            aq: audio_pacer::TARGET,
            aq_t: phase[s],
            aq_avg: audio_pacer::TARGET,
            starve: 0.0,
            a_drop: 0,
            a_drop_runs: 0,
            a_dropping: false,
            a_under: 0,
            a_qmax: 0.0,
            nudge_sum: 0.0,
            nudge_n: 0,
            armed: None,
            over_from: None,
            lag_early: false,
            surplus: 0.0,
            a_comp: 0.0,
            aq_hist: vec![0; 129],
            offs: std::collections::VecDeque::new(),
            rx_fed: 0,
            cush: 0,
            calm_since: -1.0,
            cush_t: [0.0; 5],
            cush_last_t: -1.0,
            cush_changes: 0,
            skip_since: skip::RESIDUAL_WAIT,
            skip_cuts: 0,
            skip_forced: 0,
            skip_frames: 0.0,
            q_before: Vec::new(),
            catchup_ms: None,
            comp_n: 0,
            jit_hist: vec![0; 31],
        })
        .collect();
    let mut open: BTreeMap<u64, OpenSet> = BTreeMap::new();
    let mut compose_t: Vec<f64> = Vec::new();
    // v3.1 B10: real input arrival times at the relay (by input index) and
    // the SLOWLOG blame per window
    let win_ms = dc.window_s * 1000.0;
    let mut in_t: Vec<Vec<f64>> = vec![Vec::new(); n];
    let mut blame: Vec<crate::relay::slowlog::WinAcc> = Vec::new();
    let mut prev_comp: Option<f64> = None;
    let (mut by_deadline, mut cap_waits, mut all_sub, mut seed_bad, mut seq_errors) = (0u64, 0u64, 0u64, 0u64, 0u64);
    let mut heap = BinaryHeap::new();
    let mut evseq = 0u64;
    let mut push = |heap: &mut BinaryHeap<Ev>, t: f64, kind: EvKind| {
        evseq += 1;
        heap.push(Ev { t, seq: evseq, kind });
    };
    for s in 0..n {
        push(&mut heap, step_time(st[s].anchor, 0, fs[s]), EvKind::Step(s, 0));
    }
    // composed sets reach every station (`run`'s order of link calls)
    macro_rules! deliver {
        ($sets:expr, $t:expr) => {
            for set in $sets {
                // v3.1 B10: who the room waited for (the relay's rule)
                if set.n >= lu && set.recv_bitmap != 0 {
                    let i = (set.n - lu) as usize;
                    let mut arr: Vec<(u8, u64)> = Vec::new();
                    for x in 0..n {
                        if set.recv_bitmap & (1 << x) != 0 {
                            if let Some(&a) = in_t[x].get(i).filter(|a| **a <= $t) {
                                arr.push((x as u8, (a * 1000.0) as u64));
                            }
                        }
                    }
                    let w = ($t / win_ms) as usize;
                    while blame.len() <= w {
                        blame.push(crate::relay::slowlog::WinAcc::new(blame.len() as u32));
                    }
                    let prev = prev_comp.map_or(0, |p| (p * 1000.0) as u64);
                    blame[w].credit(&arr, prev);
                    prev_comp = Some($t);
                }
                compose_t.push($t);
                for x in 0..n {
                    let mut a = downs[x].arrival($t);
                    // L26-YASTIK-SES: a burst that holds this station's sets
                    if let Some((ps, p0, pf)) = dc.pause {
                        let p1 = p0 + pf as f64 * f;
                        if x == ps && a >= p0 && a < p1 {
                            a = p1;
                        }
                    }
                    debug_assert_eq!(arrival[x].len() as u64, set.n);
                    arrival[x].push(a);
                    let k = if set.recv_bitmap & (1 << x) != 0 {
                        let o = (set.recv_bitmap & ((1u16 << x) - 1)).count_ones() as usize * K1_RECORD_LEN;
                        u16::from_le_bytes([set.data[o + 8], set.data[o + 9]])
                    } else {
                        0
                    };
                    if set.n >= lu {
                        st[x].composed.push(k);
                    }
                }
                open.remove(&set.n);
            }
        };
    }
    while let Some(ev) = heap.pop() {
        if ev.t > end {
            continue;
        }
        let t = ev.t;
        match ev.kind {
            EvKind::Step(s, k) => {
                // L26-YASTIK-SES: the dynamic cushion's poll (app20: fed only while armed)
                if let CushionMode::Adaptive(cp) = dc.cushion {
                    let x = &mut st[s];
                    let mut rx = x.rx_fed;
                    while rx < arrival[s].len() && arrival[s][rx] <= t {
                        rx += 1;
                    }
                    if x.armed.is_some() {
                        for i in x.rx_fed.max(rx.saturating_sub(cp.n))..rx {
                            x.offs.push_back(t - i as f64 * f);
                            if x.offs.len() > cp.n {
                                x.offs.pop_front();
                            }
                        }
                        let j = cushion_spread(&x.offs, cp.n, cp.q);
                        if x.offs.len() >= cp.n {
                            x.jit_hist[((j / 4.0) as usize).min(30)] += 1;
                        }
                        let th = [cp.t1_ms, cp.t2_ms, cp.t3_ms, cp.t4_ms];
                        let top = match cp.max {
                            0 | 1 | 4 => cp.max as usize,
                            _ => 2,
                        };
                        let want = th[..top].iter().filter(|&&t| j >= t).count() as i64;
                        let keep = th[..top].iter().filter(|&&t| j >= t * cp.hyst).count() as i64;
                        let before = x.cush;
                        if want > x.cush {
                            x.cush = want;
                            x.calm_since = -1.0;
                        } else if keep < x.cush {
                            if x.calm_since < 0.0 {
                                x.calm_since = t;
                            } else if t - x.calm_since >= cp.release_s * 1000.0 {
                                x.cush -= 1;
                                x.calm_since = t;
                            }
                        } else {
                            x.calm_since = -1.0;
                        }
                        if x.cush != before {
                            x.cush_changes += 1;
                        }
                    }
                    x.rx_fed = rx;
                }
                if st[s].armed.is_some() {
                    let x = &mut st[s];
                    if x.cush_last_t >= 0.0 {
                        let lvl = match dc.cushion {
                            CushionMode::Fixed(m) => m.clamp(0, 4),
                            CushionMode::Adaptive(_) => x.cush,
                            CushionMode::Off => dc.lag_margin.clamp(0, 2),
                        } as usize;
                        x.cush_t[lvl] += t - x.cush_last_t;
                    }
                    x.cush_last_t = t;
                }
                let have = arrival[s].get(st[s].g as usize).map_or(false, |&a| a <= t);
                st[s].debt = (st[s].debt + dc.debt_leak * f).min(dc.debt_max_frames * f);
                let mut next_k = k + 1;
                let mut early = false;
                st[s].lag_early = false;
                if have {
                    // layer C's starve signal: an isolated one-frame miss ended here
                    let ended = st[s].run_len;
                    st[s].starve += ((if ended == 1 { 1.0 } else { 0.0 }) - st[s].starve) / 600.0;
                    let gi = st[s].g;
                    let a = ups[s].arrival(t);
                    push(&mut heap, a, EvKind::Input(s, gi));
                    st[s].g += 1;
                    st[s].ticks += 1;
                    st[s].tick_t.push(t);
                    if st[s].run_len > 0 {
                        st[s].longest = st[s].longest.max(st[s].run_len);
                        st[s].run_len = 0;
                    }
                    // sets already queued behind the one just consumed
                    let g = st[s].g as usize;
                    let q = arrival[s][g.min(arrival[s].len())..].iter().take_while(|&&x| x <= t).count() as u64;
                    st[s].max_queue = st[s].max_queue.max(q);
                    // L26-YASTIK-SES: the usual queue before the burst, and the time back to it after
                    if let Some((ps, p0, pf)) = dc.pause {
                        let p1 = p0 + pf as f64 * f;
                        if s == ps && t >= p0 - 10_000.0 && t < p0 {
                            st[s].q_before.push(q);
                        } else if s == ps && t >= p1 && st[s].catchup_ms.is_none() && !st[s].q_before.is_empty() {
                            let mut v = st[s].q_before.clone();
                            v.sort_unstable();
                            if q <= v[v.len() / 2] {
                                st[s].catchup_ms = Some(t - p1);
                            }
                        }
                    }
                    if q >= lu {
                        if st[s].behind_since.is_none() {
                            st[s].behind_since = Some(t);
                        }
                    } else if let Some(b0) = st[s].behind_since.take() {
                        st[s].behind.push(t - b0);
                    }
                    if gi >= lu && st[s].subst.get((gi - lu) as usize).copied().unwrap_or(false) {
                        // L26-INCELEME: layer C sees it only when it differs from what was sent
                        let ii = gi - lu;
                        let seen = !dc.visible_only || st[s].composed.get(ii as usize).map_or(true, |&c| c != key(s, ii));
                        if seen {
                            st[s].last_sub = Some(gi);
                            if st[s].armed.is_none() {
                                st[s].armed = Some(st[s].ticks);
                            }
                        }
                    }
                    // L26-FIX O2: more than L sets queued proves a substitute of this station;
                    // armed when seen again after L + 1 more consumptions (app20 net_late.h)
                    if dc.lag_arm && st[s].armed.is_none() {
                        if q > lu {
                            match st[s].over_from {
                                None => st[s].over_from = Some(gi),
                                Some(g0) if gi >= g0 + lu + 1 => st[s].armed = Some(st[s].ticks),
                                _ => {}
                            }
                        } else {
                            st[s].over_from = None;
                        }
                    }
                    if dc.catchup > 1.0 {
                        match dc.catchup_rule {
                            CatchupRule::Behind => {
                                if !st[s].catching && q >= lu {
                                    st[s].catching = true;
                                } else if st[s].catching && q <= stop_at {
                                    st[s].catching = false;
                                }
                            }
                            CatchupRule::Replaced => {
                                let recent = st[s].last_sub.map_or(false, |x| gi <= x + lu + 2);
                                // L26-YASTIK-SES: the cushion keeps sets in hand (app20 Tracker min_q / lag_q)
                                let cush = match dc.cushion {
                                    CushionMode::Off => None,
                                    CushionMode::Fixed(m) => Some(m),
                                    CushionMode::Adaptive(_) => Some(st[s].cush),
                                };
                                let qmin = match cush {
                                    None => dc.catchup_min_q.max(1),
                                    Some(cu) => (dc.catchup_min_q.max(1) + cu.max(0) as u64).min(lu.max(1)),
                                };
                                let mut c = q >= qmin && (q >= lu || recent);
                                if dc.lag_arm && q >= qmin && st[s].rtt_n > 0 {
                                    let lag_q = match cush {
                                        None => (((lu as f64 - st[s].srtt / f).floor() + 2.0).clamp(1.0, lu as f64) as i64 + dc.lag_margin).max(1) as u64,
                                        Some(cu) => ((lu as f64 - st[s].srtt / f).floor() as i64 + 2 + cu).clamp(1, lu as i64) as u64,
                                    };
                                    if q >= lag_q {
                                        c = true;
                                        st[s].lag_early = true;
                                    }
                                }
                                if dc.arm_gate && st[s].armed.is_none() {
                                    c = false;
                                    st[s].lag_early = false;
                                }
                                st[s].catching = c;
                            }
                        }
                        if st[s].catching && st[s].debt > 0.0 {
                            // the frame pacer runs this station's next frame early
                            st[s].anchor = t + fs[s] / dc.catchup;
                            st[s].debt -= f - f / dc.catchup;
                            next_k = 0;
                            early = true;
                            st[s].early_frames += 1;
                            if st[s].early_run == 0 {
                                st[s].early_episodes += 1;
                            }
                            st[s].early_run += 1;
                            st[s].early_run_max = st[s].early_run_max.max(st[s].early_run);
                        } else {
                            st[s].early_run = 0;
                        }
                    }
                } else {
                    st[s].stall_frames += 1;
                    st[s].run_len += 1;
                    st[s].starve += (0.0 - st[s].starve) / 600.0;
                    st[s].debt = (st[s].debt + f).min(dc.debt_max_frames * f);
                    if let Some(b0) = st[s].behind_since.take() {
                        st[s].behind.push(t - b0);
                    }
                    if st[s].catching {
                        st[s].catching = false;
                    }
                }
                let nt = if dc.audio.get(s).copied().unwrap_or(false) {
                    // L26-INCELEME: app20's audio-led pacer (module audio_pacer)
                    use audio_pacer::*;
                    let x = &mut st[s];
                    let per_sample_ms = 1000.0 / HZ * (1.0 + dc.clock_ppm.get(s).copied().unwrap_or(0.0) * 1e-6);
                    let te = t + EMU_MS;
                    // the device drained since the last push
                    let drained = (te - x.aq_t) / per_sample_ms;
                    if drained > x.aq {
                        x.a_under += 1;
                        x.aq = 0.0;
                    } else {
                        x.aq -= drained;
                    }
                    x.aq_t = te;
                    // this frame's samples (drain_audio: dropped above floor + slack)
                    let spf = HZ * f / 1000.0;
                    // L26-FIX O1: this frame's block, shortened by the surplus the catch-up left
                    let mut blk = spf;
                    if dc.audio_compress > 0.0 && x.surplus > 0.0 {
                        let k = x.surplus.min(dc.audio_compress * spf);
                        blk -= k;
                        x.surplus -= k;
                        x.a_comp += k;
                        x.comp_n += 1;
                    }
                    // L26-YASTIK-SES: the skip planner (app20 SkipPlanner; the hold for its search is
                    // not modelled: the queue counts it, as the app's pacer does)
                    let mut skip_cut = 0.0;
                    if dc.audio_skip && x.armed.is_some() {
                        use skip::*;
                        x.skip_since += spf;
                        let planned = (x.skip_since >= SPACING && x.surplus >= MAX + SEARCH) || (x.skip_since >= RESIDUAL_WAIT && x.surplus >= MIN);
                        let forced = x.aq + spf + CAP_GUARD > TARGET + SLACK;
                        if forced || planned {
                            let held = if planned { (x.surplus + HOLD_BELOW).min(WINDOW) } else { 0.0 } + spf;
                            let want = if forced { MAX } else { x.surplus.min(MAX) };
                            let c = want.min(held - FADE).min(x.aq + blk).max(0.0);
                            if c >= 32.0 {
                                skip_cut = c;
                                x.skip_cuts += 1;
                                x.skip_forced += forced as u64;
                                x.skip_frames += c;
                                x.surplus = (x.surplus - c).max(0.0);
                                x.skip_since = 0.0;
                            }
                        }
                    }
                    if early && dc.early_audio_drop {
                        // queue only what the device drains in the shortened period (spf / factor)
                        x.a_drop += 1;
                        x.a_dropping = false;
                        x.aq += spf / dc.catchup;
                    } else if x.aq > TARGET + SLACK {
                        x.a_drop += 1;
                        if !x.a_dropping {
                            x.a_drop_runs += 1;
                        }
                        x.a_dropping = true;
                        // a dropped block takes its share of the surplus with it
                        x.surplus = (x.surplus - blk).max(0.0);
                    } else {
                        x.aq += blk - skip_cut;
                        x.a_dropping = false;
                    }
                    x.a_qmax = x.a_qmax.max(x.aq);
                    x.aq_hist[((x.aq / 64.0) as usize).min(128)] += 1;
                    // net_pace_frame (decided after this frame's push, for the next frame)
                    // never more than the queue holds above its target (app20: it only cancels a slow-down)
                    // L26-YASTIK-SES: with skips the surplus waits in the queue for its cut, so the clamp allows
                    // the queue's own ripple of one block (else every low point of the ripple ate surplus)
                    let ripple = if dc.audio_skip { spf } else { 0.0 };
                    x.surplus = x.surplus.min((x.aq + ripple - TARGET).max(0.0));
                    let o1 = dc.audio_compress > 0.0 || dc.audio_skip;
                    let seen_q = if o1 { x.aq - x.surplus } else { x.aq };
                    if early && o1 {
                        x.surplus += spf * (1.0 - 1.0 / dc.catchup);
                    }
                    x.aq_avg += (seen_q - x.aq_avg) * 0.05;
                    let err = (x.aq_avg - TARGET) / TARGET;
                    let mut nudge = (err * 0.002).clamp(-0.002, 0.002);
                    let r = x.starve;
                    let ds = if r > 0.001 { (0.002f64).min((r - 0.001) / 0.009 * 0.002) } else { 0.0 };
                    if err >= 0.0 && !(dc.lag_no_starve && x.lag_early) {
                        nudge += ds;
                    }
                    x.nudge_sum += nudge;
                    x.nudge_n += 1;
                    let period = f * (1.0 + nudge) / if early { dc.catchup } else { 1.0 };
                    x.due += period;
                    if x.aq < LOW_WATER {
                        if x.due > te {
                            x.due = te;
                        }
                        if x.due + 30.0 * period < te {
                            x.due = te - 30.0 * period;
                        }
                    } else if x.due + RESYNC_PERIODS * period < te {
                        x.due = te;
                    }
                    x.due.max(te)
                } else {
                    step_time(st[s].anchor, next_k, fs[s])
                };
                push(&mut heap, nt, EvKind::Step(s, next_k));
            }
            EvKind::Input(s, i) => {
                let nset = i + lu;
                if in_t[s].len() as u64 == i {
                    in_t[s].push(t);
                }
                if let (true, RttEst::Smoothed { .. }) = (deadline_on, dc.est) {
                    // the relay's RTT sample of this link now
                    let x = ups[s].sample_delay(t) + downs[s].sample_delay(t);
                    let e = &mut st[s];
                    if e.rtt_n == 0 {
                        // a settled estimator: the relay has measured the
                        // link since the lobby
                        e.srtt = x;
                        e.rttvar = 0.0;
                    } else {
                        e.rttvar = 0.75 * e.rttvar + 0.25 * (e.srtt - x).abs();
                        e.srtt = 0.875 * e.srtt + 0.125 * x;
                    }
                    e.rtt_n += 1;
                }
                if nset < seq.next_n() {
                    // closed with a substitute: drop, remember its presses
                    let r = key(s, i);
                    let prev = if i == 0 { 0 } else { key(s, i - 1) };
                    st[s].pending |= r & !prev;
                    if st[s].known.map_or(true, |(ki, _)| i > ki) {
                        st[s].known = Some((i, r));
                    }
                    st[s].late += 1;
                    if let Some(&ct) = compose_t.get((nset - lu) as usize) {
                        st[s].late_ms.push(t - ct);
                    }
                } else {
                    let base = key(s, i);
                    let last = st[s].last_keys;
                    let kk = apply_carry(dc.carry, base, last, &mut st[s].pending);
                    let mut rec = model_record(s as u8, members, nset, kk);
                    if touching(s, i) {
                        rec = touch_record(rec, i);
                    }
                    st[s].last_keys = kk;
                    st[s].last_real = rec;
                    st[s].last_real_keys = base;
                    if st[s].known.map_or(true, |(ki, _)| i > ki) {
                        st[s].known = Some((i, base));
                    }
                    st[s].subst.push(false);
                    if deadline_on {
                        let (est, var_skip) = match dc.est {
                            RttEst::Static => (dc.rtt_est_ms.get(s).copied().unwrap_or(0.0), false),
                            RttEst::Smoothed { k } => {
                                let v = k * st[s].rttvar;
                                (st[s].srtt + v.min(dc.var_cap_ms), v > dc.need_skip_var_ms)
                            }
                        };
                        let os = open.entry(nset).or_insert(OpenSet {
                            arrived: 0,
                            first_t: t,
                            need: f64::INFINITY,
                            dl: f64::INFINITY,
                            seed_src: rec,
                            capped: false,
                        });
                        os.arrived |= 1 << s;
                        os.dl = match dc.policy {
                            ClosePolicy::First { delta_ms } => os.first_t + delta_ms,
                            ClosePolicy::Slack { margin_ms } => {
                                if matches!(dc.est, RttEst::Static) || (est <= lf && !var_skip) {
                                    os.need = os.need.min(t + lf - est);
                                }
                                // never before the inputs that arrive with the first one
                                (os.need + margin_ms).max(os.first_t + 1.0)
                            }
                            ClosePolicy::Lockstep => f64::INFINITY,
                        };
                        let dl = os.dl;
                        if dl > t {
                            push(&mut heap, dl, EvKind::Close(nset));
                        }
                    }
                    match seq.add_inputs(s as u8, i, &[&rec[..]]) {
                        Ok(sets) => deliver!(sets, t),
                        Err(_) => seq_errors += 1,
                    }
                }
            }
            EvKind::Close(_) => {}
        }
        if !deadline_on {
            continue;
        }
        // close every set whose deadline has passed, in order
        loop {
            let nn = seq.next_n();
            let Some(os) = open.get_mut(&nn) else { break };
            if os.dl > t {
                break;
            }
            let missing: Vec<usize> = (0..n).filter(|&s| os.arrived & (1 << s) == 0).collect();
            if missing.is_empty() {
                break;
            }
            let i = nn - lu;
            let stale = |x: &St| match x.known {
                Some((ki, _)) => i.saturating_sub(ki),
                None => i + 1,
            };
            let blocked = missing.iter().any(|&s| stale(&st[s]) > dc.max_stale || !can_sub(&st[s].last_real))
                || !set_allows_substitute(&[&os.seed_src[..]]);
            if blocked {
                if !os.capped {
                    os.capped = true;
                    cap_waits += 1;
                }
                break;
            }
            if os.arrived == 0 {
                all_sub += 1;
            }
            let seed_src = os.seed_src;
            let mut sets = Vec::new();
            for &s in &missing {
                let base = if dc.fresh {
                    st[s].known.map_or(st[s].last_real_keys, |x| x.1)
                } else {
                    st[s].last_real_keys
                };
                let last = st[s].last_keys;
                let kk = apply_carry(dc.carry, base, last, &mut st[s].pending);
                let Some(rec) = late_record(&st[s].last_real, &seed_src, kk) else {
                    unreachable!("checked substitutable");
                };
                if rec[0x0C..0x10] != seed_of(nn).to_le_bytes() {
                    seed_bad += 1;
                }
                st[s].last_keys = kk;
                let age = stale(&st[s]);
                st[s].sub_age.push(age);
                let wi = (t / win_ms) as usize;
                if st[s].win_subst.len() <= wi {
                    st[s].win_subst.resize(wi + 1, 0);
                }
                st[s].win_subst[wi] += 1;
                st[s].substituted += 1;
                if kk != key(s, i) {
                    st[s].subst_visible += 1;
                }
                st[s].subst.push(true);
                match seq.add_inputs(s as u8, i, &[&rec[..]]) {
                    Ok(v) => sets.extend(v),
                    Err(_) => seq_errors += 1,
                }
            }
            if sets.is_empty() {
                // the sequencer did not compose (should not happen)
                seq_errors += 1;
                break;
            }
            by_deadline += 1;
            deliver!(sets, t);
        }
    }
    let frames = end / f;
    let mut stations = Vec::new();
    for s in 0..n {
        let x = &mut st[s];
        if let Some(b0) = x.behind_since.take() {
            x.behind.push(end - b0);
        }
        if x.run_len > 0 {
            x.longest = x.longest.max(x.run_len);
        }
        let (wmin, wp10, wb) = window_stats(&x.tick_t, end, dc.window_s * 1000.0, f);
        // the composed stream in input space: index i = set n - L
        let ncomp = x.composed.len().min(x.subst.len());
        let comp: Vec<u16> = x.composed[..ncomp].to_vec();
        let real: Vec<u16> = (0..ncomp as u64).map(|i| key(s, i)).collect();
        let w = dc.press_window;
        let (ka, la, _, da) = match_edges(&edges(&real, KEY_A), &edges(&comp, KEY_A), w);
        let (mut pall, mut lall, mut spall) = (0u64, 0u64, 0u64);
        for b in 0..14 {
            let bit = 1u16 << b;
            if bit & KEY_MASK == 0 {
                continue;
            }
            let re = edges(&real, bit);
            let (k, lo, sp, _) = match_edges(&re, &edges(&comp, bit), w);
            pall += k + lo;
            lall += lo;
            spall += sp;
        }
        // A presses all of whose pressed inputs were substituted
        let subst = &x.subst[..ncomp];
        let mut hidden = 0u64;
        for &e in &edges(&real, KEY_A) {
            let mut j = e as usize;
            let mut all = true;
            while j < real.len() && real[j] & KEY_A != 0 {
                if !subst.get(j).copied().unwrap_or(false) {
                    all = false;
                    break;
                }
                j += 1;
            }
            if all {
                hidden += 1;
            }
        }
        let mism = comp.iter().zip(&real).filter(|(a, b)| a != b).count() as u64;
        let mut runs: Vec<u64> = Vec::new();
        let mut cur = 0u64;
        for &b in x.subst.iter() {
            if b {
                cur += 1;
            } else if cur > 0 {
                runs.push(cur);
                cur = 0;
            }
        }
        if cur > 0 {
            runs.push(cur);
        }
        let bsum: f64 = x.behind.iter().sum();
        stations.push(StationOut {
            ticks: x.ticks,
            speed: x.ticks as f64 / frames,
            win_min: wmin,
            win_p10: wp10,
            win_below98: wb,
            substituted: x.substituted,
            subst_per_min: x.substituted as f64 / (cfg.seconds / 60.0),
            late_dropped: x.late,
            subst_age_mean: if x.sub_age.is_empty() { 0.0 } else { x.sub_age.iter().sum::<u64>() as f64 / x.sub_age.len() as f64 },
            subst_age_max: x.sub_age.iter().copied().max().unwrap_or(0),
            subst_runs: runs.len() as u64,
            subst_run_mean: if runs.is_empty() { 0.0 } else { runs.iter().sum::<u64>() as f64 / runs.len() as f64 },
            subst_run_max: runs.iter().copied().max().unwrap_or(0),
            stall_frames: x.stall_frames,
            longest_freeze: x.longest,
            behind_episodes: x.behind.len() as u64,
            behind_ms_mean: if x.behind.is_empty() { 0.0 } else { bsum / x.behind.len() as f64 },
            behind_ms_max: x.behind.iter().cloned().fold(0.0, f64::max),
            behind_frac: bsum / end,
            max_queue: x.max_queue,
            presses_a: ka + la,
            lost_a: la,
            presses_all: pall,
            lost_all: lall,
            hidden_a: hidden,
            spurious_all: spall,
            a_delay_mean: if ka > 0 { da as f64 / ka as f64 } else { 0.0 },
            key_mismatch: mism,
            subst_visible: x.subst_visible,
            sub_age_hist: {
                let mut h = vec![0u64; 41];
                for &a in &x.sub_age {
                    h[(a as usize).min(40)] += 1;
                }
                h
            },
            late_ms: std::mem::take(&mut x.late_ms),
            early_frames: x.early_frames,
            early_episodes: x.early_episodes,
            early_run_max: x.early_run_max,
            audio_dropped_frames: x.a_drop,
            audio_drop_runs: x.a_drop_runs,
            audio_underruns: x.a_under,
            audio_q_max: x.a_qmax,
            nudge_mean: if x.nudge_n > 0 { x.nudge_sum / x.nudge_n as f64 } else { 0.0 },
            audio_q_hist: std::mem::take(&mut x.aq_hist),
            audio_compressed: x.a_comp,
            armed_at: x.armed,
            skip_cuts: x.skip_cuts,
            skip_forced: x.skip_forced,
            skip_frames: x.skip_frames,
            cushion_share: {
                let tot: f64 = x.cush_t.iter().sum();
                if tot > 0.0 { [x.cush_t[0] / tot, x.cush_t[1] / tot, x.cush_t[2] / tot, x.cush_t[3] / tot, x.cush_t[4] / tot] } else { [0.0; 5] }
            },
            cushion_changes: x.cush_changes,
            catchup_ms: x.catchup_ms,
            compress_blocks: x.comp_n,
            jit_hist: std::mem::take(&mut x.jit_hist),
            win_subst: std::mem::take(&mut x.win_subst),
            sec_ticks: {
                let mut v = vec![0u32; cfg.seconds.floor() as usize];
                for &t in &x.tick_t {
                    if let Some(c) = v.get_mut((t / 1000.0) as usize) {
                        *c += 1;
                    }
                }
                v
            },
        });
    }
    let (rmin, rp10, _) = window_stats(&compose_t, end, dc.window_s * 1000.0, f);
    let nw = (end / win_ms).floor() as usize;
    let mut relay_wins = vec![0.0f64; nw];
    for &t in &compose_t {
        let w = (t / win_ms) as usize;
        if w < nw {
            relay_wins[w] += 1.0;
        }
    }
    for x in relay_wins.iter_mut() {
        *x /= win_ms / f;
    }
    let blame_ms: Vec<Vec<f64>> =
        (0..n).map(|s| (0..nw).map(|w| blame.get(w).map_or(0.0, |b| b.m[s].wait_us as f64 / 1000.0)).collect()).collect();
    let blame_w1w3: Vec<(u32, u32)> =
        (0..n).map(|s| blame.iter().fold((0, 0), |a, b| (a.0 + b.m[s].w1, a.1 + b.m[s].w3))).collect();
    DeadlineResult {
        l,
        n,
        frames,
        policy: dc.policy.clone(),
        carry: dc.carry,
        catchup: dc.catchup,
        est: dc.est,
        relay_speed: compose_t.iter().filter(|&&t| t <= end).count() as f64 / frames,
        relay_win_min: rmin,
        relay_win_p10: rp10,
        stations,
        sets_composed: seq.stats.sets_composed,
        sets_by_deadline: by_deadline,
        cap_waits,
        all_substitute_sets: all_sub,
        subst_seed_bad: seed_bad,
        seq_asserts: seq.asserts.total(),
        seq_errors,
        relay_wins,
        blame_ms,
        blame_w1w3,
    }
}

/// Time-sampled RTT quantiles (p50, p95, p99, ms) of a link pair, every
/// 13.7 ms (the relay's ~73 samples/s) over `secs`.
pub fn rtt_quantiles(up: &mut dyn DelayModel, down: &mut dyn DelayModel, secs: f64) -> (f64, f64, f64) {
    let mut v: Vec<f64> = Vec::new();
    let mut t = 0.0;
    while t < secs * 1000.0 {
        let u = up.sample_delay(t);
        v.push(u + down.sample_delay(t + u));
        t += 13.7;
    }
    v.sort_by(|a, b| a.partial_cmp(b).unwrap_or(Ordering::Equal));
    let q = |p: f64| v[((v.len() - 1) as f64 * p) as usize];
    (q(0.5), q(0.95), q(0.99))
}

#[cfg(test)]
mod tests {
    use super::super::{run, SynthLink};
    use super::*;

    fn links(n: usize, base: f64, jit: f64, rate: f64, seed: u64, secs: f64) -> (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
        let mut rng = Rng::new(seed);
        let h = secs * 1000.0 + 2000.0;
        let ups: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        let mut downs: Vec<SynthLink> = (0..n).map(|_| SynthLink::new(&mut rng, base, jit, rate, (100.0, 300.0), h)).collect();
        for i in 0..n {
            downs[i].set_outages(ups[i].outages().to_vec());
        }
        (
            ups.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
            downs.into_iter().map(|x| Box::new(x) as Box<dyn DelayModel>).collect(),
        )
    }

    /// `good` stations at one-way `base` plus one station (the last) whose
    /// links carry `sched` (half the extra RTT each way).
    fn room(good: usize, base: f64, sched: &[(f64, f64, f64)], seed: u64) -> (Vec<Box<dyn DelayModel>>, Vec<Box<dyn DelayModel>>) {
        let mut rng = Rng::new(seed);
        let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
        let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
        for _ in 0..good {
            ups.push(Box::new(SpikyLink::new(&mut rng, base, 0.7, Vec::new(), 0.5)));
            downs.push(Box::new(SpikyLink::new(&mut rng, base, 0.7, Vec::new(), 0.5)));
        }
        ups.push(Box::new(SpikyLink::new(&mut rng, 22.5, 0.7, sched.to_vec(), 0.5)));
        downs.push(Box::new(SpikyLink::new(&mut rng, 22.5, 0.7, sched.to_vec(), 0.5)));
        (ups, downs)
    }

    fn rcfg(n: usize, l: u32, secs: f64, seed: u64, pacing: Pacing) -> ReplayCfg {
        ReplayCfg { n, l, pacing, seconds: secs, phases: None, seed, delta_ms: 8.0 }
    }

    /// Lockstep with today's client is `run`, tick for tick (same link calls
    /// in the same order), on calm and outage-heavy links, both pacings.
    #[test]
    fn lockstep_is_run_bit_for_bit() {
        for case in 0..24u64 {
            let n = 1 + (case % 8) as usize;
            let l = 2 + (case % 4) as u32;
            let pacing = if case % 2 == 0 { Pacing::Even } else { Pacing::Paired };
            let (base, jit, rate) = [(2.0, 3.0, 0.0), (22.0, 4.0, 1.0 / 5.0), (40.0, 8.0, 1.0)][(case % 3) as usize];
            let cfg = rcfg(n, l, 20.0, 100 + case, pacing);
            let (mut u1, mut d1) = links(n, base, jit, rate, case, 20.0);
            let (mut u2, mut d2) = links(n, base, jit, rate, case, 20.0);
            let a = run(&cfg, &mut u1, &mut d1);
            let b = run_deadline(&cfg, &DeadlineCfg::lockstep(), &mut u2, &mut d2);
            let ticks: Vec<u64> = b.stations.iter().map(|s| s.ticks).collect();
            assert_eq!(a.ticks, ticks, "case {}", case);
            assert_eq!(a.sets_composed, b.sets_composed, "case {}", case);
            assert_eq!(a.longest_stall, b.stations.iter().map(|s| s.longest_freeze).max().unwrap(), "case {}", case);
            assert_eq!((b.sets_by_deadline, b.seq_asserts, b.seq_errors), (0, 0, 0));
            for s in &b.stations {
                assert_eq!((s.substituted, s.lost_all, s.spurious_all, s.key_mismatch), (0, 0, 0, 0), "case {}", case);
            }
        }
    }

    /// One station with 150 ms clusters: lockstep slows the whole room; the
    /// deadline keeps the others at real time, the stream stays valid, and
    /// with the carry no press is lost or invented.
    #[test]
    fn deadline_keeps_the_others_at_real_time() {
        let secs = 120.0;
        let mut rng = Rng::new(9);
        let prof = SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.2, 0.8), gap_s: 1.5, extra_ms: (120.0, 160.0) };
        let sched = prof.schedule(&mut rng, secs * 1000.0 + 2000.0);
        let est = vec![21.4, 21.4, 21.4, 46.4];
        let cfg = rcfg(4, 4, secs, 3, Pacing::Even);
        let (mut u, mut d) = room(3, 10.0, &sched, 5);
        let lock = run_deadline(&cfg, &DeadlineCfg::lockstep(), &mut u, &mut d);
        assert!(lock.stations[0].speed < 0.95, "lockstep {}", lock.stations[0].speed);
        let (mut u, mut d) = room(3, 10.0, &sched, 5);
        let dl = run_deadline(&cfg, &DeadlineCfg::recommended(est), &mut u, &mut d);
        for s in &dl.stations[..3] {
            assert!(s.speed > 0.985 && s.win_min > 0.97, "{:?}", s);
            assert!(s.substituted <= 5, "{:?}", s);
        }
        let late = &dl.stations[3];
        assert!(late.substituted > 0 && late.late_dropped > 0, "{:?}", late);
        assert!(late.speed > 0.985, "the late station catches up: {:?}", late);
        assert_eq!((late.lost_all, late.spurious_all), (0, 0), "{:?}", late);
        assert_eq!((dl.seq_asserts, dl.seq_errors, dl.subst_seed_bad, dl.all_substitute_sets), (0, 0, 0, 0));
        // substitutes that repeat the last composed keys lose presses without
        // the carry; the carry alone keeps them
        let mut off = DeadlineCfg::recommended(vec![21.4, 21.4, 21.4, 46.4]);
        off.carry = Carry::Off;
        off.fresh = false;
        let (mut u, mut d) = room(3, 10.0, &sched, 5);
        let r = run_deadline(&cfg, &off, &mut u, &mut d);
        assert!(r.stations[3].lost_a > 0 && r.stations[3].lost_all > 0, "{:?}", r.stations[3]);
        off.carry = Carry::Full;
        let (mut u, mut d) = room(3, 10.0, &sched, 5);
        let r = run_deadline(&cfg, &off, &mut u, &mut d);
        // (with stale keys a carried press can show twice: press, the stale
        // key released, the real key still held -- one reason for `fresh`)
        assert_eq!(r.stations[3].lost_a, 0, "{:?}", r.stations[3]);
    }

    /// C-DOKUNMA (P5, H-155): the late station plays with the stylus (down
    /// in runs of ~1-4 s, dragging). With the B15 rule a touching last record
    /// makes the set wait (the whole room slows); with P5 it is filled like
    /// a held key and the others keep real time. Printed with --nocapture.
    #[test]
    fn touching_late_station_is_filled() {
        let secs = 120.0;
        let mut rng = Rng::new(9);
        let prof = SpikeProfile { period_s: 1.0, window_s: 1.0, phase_s: 0.0, cluster_s: (0.2, 0.8), gap_s: 1.5, extra_ms: (120.0, 160.0) };
        let sched = prof.schedule(&mut rng, secs * 1000.0 + 2000.0);
        let est = vec![21.4, 21.4, 21.4, 46.4];
        let cfg = rcfg(4, 4, secs, 3, Pacing::Even);
        // down for 60..240 inputs, up for 30..120, cyclic
        let mut tr = Rng::new(17);
        let mut stream = Vec::new();
        while stream.len() < 9000 {
            let down = 60 + (tr.next_u64() % 180) as usize;
            let up = 30 + (tr.next_u64() % 90) as usize;
            stream.extend(std::iter::repeat(true).take(down));
            stream.extend(std::iter::repeat(false).take(up));
        }
        let share = stream.iter().filter(|t| **t).count() as f64 / stream.len() as f64;
        let mut out = Vec::new();
        for fill in [false, true] {
            let mut dc = DeadlineCfg::recommended(est.clone());
            dc.touch = vec![Vec::new(), Vec::new(), Vec::new(), stream.clone()];
            dc.touch_fill = fill;
            let (mut u, mut d) = room(3, 10.0, &sched, 5);
            let r = run_deadline(&cfg, &dc, &mut u, &mut d);
            assert_eq!((r.seq_asserts, r.seq_errors, r.subst_seed_bad, r.all_substitute_sets), (0, 0, 0, 0));
            let late = &r.stations[3];
            assert_eq!((late.lost_all, late.spurious_all), (0, 0), "{:?}", late);
            let others = r.stations[..3].iter().map(|x| x.speed).fold(f64::INFINITY, f64::min);
            println!(
                "touch share {:.2} fill {}: cap_waits {} by_deadline {} late substituted {} others' speed min {:.4} win_min {:.4} relay speed {:.4}",
                share, fill, r.cap_waits, r.sets_by_deadline, late.substituted, others,
                r.stations[..3].iter().map(|x| x.win_min).fold(f64::INFINITY, f64::min), r.relay_speed
            );
            out.push((r.cap_waits, late.substituted, others));
        }
        let (b15, p5) = (out[0], out[1]);
        assert!(b15.0 > 10 * p5.0.max(1), "B15 waits {} vs P5 {}", b15.0, p5.0);
        assert!(p5.1 > b15.1, "P5 fills more: {} vs {}", p5.1, b15.1);
        assert!(p5.2 > 0.985 && p5.2 > b15.2, "the others keep real time: {} vs {}", p5.2, b15.2);
    }

    /// Without the client's catch-up the late station never gets back: after
    /// its first cluster it stays behind and is replaced far more often.
    #[test]
    fn no_catchup_stays_behind() {
        let secs = 60.0;
        let sched = vec![(10_000.0, 10_400.0, 150.0)];
        let cfg = rcfg(4, 4, secs, 4, Pacing::Even);
        let est = vec![21.4, 21.4, 21.4, 46.4];
        let mut a = DeadlineCfg::recommended(est.clone());
        a.max_stale = u64::MAX;
        let mut b = a.clone();
        b.catchup = 1.0;
        let (mut u, mut d) = room(3, 10.0, &sched, 6);
        let with = run_deadline(&cfg, &a, &mut u, &mut d);
        let (mut u, mut d) = room(3, 10.0, &sched, 6);
        let without = run_deadline(&cfg, &b, &mut u, &mut d);
        assert!(with.stations[3].substituted < 150, "{:?}", with.stations[3]);
        assert!(without.stations[3].substituted > 1000, "{:?}", without.stations[3]);
        assert!(with.stations[3].behind_ms_max < 1000.0, "{:?}", with.stations[3]);
    }

    /// L26-INCELEME: the same single 150-ms cluster with app20's audio-led
    /// pacer on every station. The catch-up's early frames fill the audio
    /// queue and the queue's timer trim takes them back, so the station that
    /// stalled stays behind and is substituted for the rest of the run; with
    /// the ideal timer (`no_catchup_stays_behind`) it recovers. The steady
    /// stations are unaffected either way.
    #[test]
    fn audio_pacer_keeps_a_stalled_station_behind() {
        let secs = 60.0;
        let sched = vec![(10_000.0, 10_400.0, 150.0)];
        let cfg = rcfg(4, 4, secs, 4, Pacing::Even);
        let est = vec![21.4, 21.4, 21.4, 46.4];
        let mut ideal = DeadlineCfg::recommended(est.clone());
        ideal.max_stale = u64::MAX;
        ideal.visible_only = true;
        let mut audio = ideal.clone();
        audio.audio = vec![true; 4];
        let (mut u, mut d) = room(3, 10.0, &sched, 6);
        let a = run_deadline(&cfg, &ideal, &mut u, &mut d);
        let (mut u, mut d) = room(3, 10.0, &sched, 6);
        let b = run_deadline(&cfg, &audio, &mut u, &mut d);
        assert!(a.stations[3].substituted < 300, "{:?}", a.stations[3]);
        // after the cluster: substituted in long unbroken runs (measured: 1,728 of ~3,000 sets, one run of
        // 1,609 = 27 s), against < 300 and short runs with the ideal timer
        assert!(b.stations[3].substituted > 1200 && b.stations[3].subst_run_max > 1000, "{:?}", b.stations[3]);
        assert!(a.stations[3].subst_run_max < 300, "{:?}", a.stations[3]);
        for s in 0..3 {
            assert!(b.stations[s].substituted < 50 && b.stations[s].speed > 0.995, "{:?}", b.stations[s]);
        }
        assert_eq!((b.seq_asserts, b.seq_errors, b.subst_seed_bad, b.all_substitute_sets), (0, 0, 0, 0));
    }

    /// L26-FIX: the client's fix options (O1 time compression, O2 lag arming
    /// and rule, the arm gate) change nothing in a lockstep room: no station
    /// ever holds more than L sets there, nothing arms, every tick and every
    /// audio figure is the same as without them.
    #[test]
    fn fix_leaves_a_lockstep_room_unchanged() {
        for case in 0..12u64 {
            let n = 2 + (case % 7) as usize;
            let l = 2 + (case % 8) as u32;
            let (base, jit, rate) = [(2.0, 3.0, 0.0), (22.0, 4.0, 1.0 / 5.0), (40.0, 8.0, 1.0)][(case % 3) as usize];
            let cfg = rcfg(n, l, 30.0, 300 + case, Pacing::Even);
            let plain = DeadlineCfg { catchup: 2.0, visible_only: true, audio: vec![true; n], ..DeadlineCfg::lockstep() };
            let fix = DeadlineCfg { arm_gate: true, lag_arm: true, lag_no_starve: true, audio_compress: 0.25, ..plain.clone() };
            let (mut u1, mut d1) = links(n, base, jit, rate, case, 30.0);
            let (mut u2, mut d2) = links(n, base, jit, rate, case, 30.0);
            let a = run_deadline(&cfg, &plain, &mut u1, &mut d1);
            let b = run_deadline(&cfg, &fix, &mut u2, &mut d2);
            for (x, y) in a.stations.iter().zip(&b.stations) {
                assert_eq!((x.ticks, x.stall_frames, x.early_frames), (y.ticks, y.stall_frames, y.early_frames), "case {}", case);
                assert_eq!((x.audio_dropped_frames, x.audio_underruns, x.audio_q_hist.clone()), (y.audio_dropped_frames, y.audio_underruns, y.audio_q_hist.clone()));
                assert!(y.max_queue <= l as u64, "case {}: {} sets queued at L = {}", case, y.max_queue, l);
                assert_eq!((y.armed_at, y.early_frames, y.audio_compressed), (None, 0, 0.0), "case {}", case);
            }
            assert_eq!(a.sets_composed, b.sets_composed);
        }
    }

    /// L26-FIX: the stalled station of `audio_pacer_keeps_a_stalled_station_behind`
    /// with O1 + O2: it catches up after the cluster, its audio queue stays
    /// off the cap, and the others keep real time; an idle station (every
    /// substitute byte-identical) is armed by its lag and catches up too.
    #[test]
    fn fix_catches_up_a_stalled_station() {
        let secs = 60.0;
        let sched = vec![(10_000.0, 10_400.0, 150.0)];
        let cfg = rcfg(4, 4, secs, 4, Pacing::Even);
        let mut built = DeadlineCfg::recommended(Vec::new());
        built.max_stale = u64::MAX;
        built.visible_only = true;
        built.audio = vec![true; 4];
        built.arm_gate = true;
        let fix = DeadlineCfg { lag_arm: true, lag_no_starve: true, audio_compress: 0.25, ..built.clone() };
        for idle in [false, true] {
            let keys = if idle { vec![Vec::new(), Vec::new(), Vec::new(), vec![0u16]] } else { Vec::new() };
            let (b, f) = (DeadlineCfg { keys: keys.clone(), ..built.clone() }, DeadlineCfg { keys, ..fix.clone() });
            let (mut u, mut d) = room(3, 10.0, &sched, 6);
            let a = run_deadline(&cfg, &b, &mut u, &mut d);
            let (mut u, mut d) = room(3, 10.0, &sched, 6);
            let x = run_deadline(&cfg, &f, &mut u, &mut d);
            let (sa, sx) = (&a.stations[3], &x.stations[3]);
            assert!(sa.substituted > 1200, "idle {}: as built {:?}", idle, sa.substituted);
            assert!(sx.armed_at.is_some(), "idle {}", idle);
            if idle {
                // measured: as built never armed, 4.0 frames behind on average; fixed 2.1 (the lag rule's
                // margin: this station's RTT leaves 1.3 frames of its 4, so it stays one set inside lag_q)
                assert!(sa.armed_at.is_none() && sa.subst_age_mean > 3.5, "{}", sa.subst_age_mean);
                assert!(sx.subst_age_mean < 2.5, "{}", sx.subst_age_mean);
            } else {
                // measured: 1,728 substitutes in a run of 1,609 against 46 in a run of 46
                assert!(sx.substituted < 400 && sx.subst_run_max < 400, "fixed {:?}", sx.substituted);
            }
            assert_eq!(sx.audio_dropped_frames, 0, "idle {}", idle);
            assert!(sx.audio_q_max < audio_pacer::TARGET + audio_pacer::SLACK - 1000.0, "idle {}: {}", idle, sx.audio_q_max);
            for s in 0..3 {
                assert!(x.stations[s].speed > 0.995 && x.stations[s].substituted < 50, "{:?}", x.stations[s]);
            }
            assert!(x.relay_speed <= 1.0001, "{}", x.relay_speed);
            assert_eq!((x.seq_asserts, x.seq_errors, x.subst_seed_bad, x.all_substitute_sets), (0, 0, 0, 0));
        }
    }

    /// L26-YASTIK-SES: the skip planner and the adaptive cushion leave a
    /// lockstep room exactly as it was (nothing arms, so neither acts).
    #[test]
    fn yastik_leaves_a_lockstep_room_unchanged() {
        // KUCUK-2: also with the optional four-level maximum (Gelişmiş "4 kare")
        for (case, max) in (0..12u64).flat_map(|c| [(c, 2i64), (c, 4i64)]) {
            let n = 2 + (case % 7) as usize;
            let l = 2 + (case % 8) as u32;
            let (base, jit, rate) = [(2.0, 3.0, 0.0), (22.0, 4.0, 1.0 / 5.0), (40.0, 8.0, 1.0)][(case % 3) as usize];
            let cfg = rcfg(n, l, 30.0, 300 + case, Pacing::Even);
            let plain = DeadlineCfg { catchup: 2.0, visible_only: true, audio: vec![true; n], ..DeadlineCfg::lockstep() };
            let new = DeadlineCfg {
                arm_gate: true,
                lag_arm: true,
                lag_no_starve: true,
                audio_skip: true,
                cushion: CushionMode::Adaptive(CushionParams { max, ..CushionParams::APP }),
                ..plain.clone()
            };
            let (mut u1, mut d1) = links(n, base, jit, rate, case, 30.0);
            let (mut u2, mut d2) = links(n, base, jit, rate, case, 30.0);
            let a = run_deadline(&cfg, &plain, &mut u1, &mut d1);
            let b = run_deadline(&cfg, &new, &mut u2, &mut d2);
            for (x, y) in a.stations.iter().zip(&b.stations) {
                assert_eq!((x.ticks, x.stall_frames, x.early_frames), (y.ticks, y.stall_frames, y.early_frames), "case {}", case);
                assert_eq!((x.audio_dropped_frames, x.audio_underruns, x.audio_q_hist.clone()), (y.audio_dropped_frames, y.audio_underruns, y.audio_q_hist.clone()));
                assert_eq!((y.armed_at, y.skip_cuts, y.cushion_changes), (None, 0, 0), "case {}", case);
            }
            assert_eq!(a.sets_composed, b.sets_composed);
        }
    }

    /// L26-YASTIK-SES: the stalled station of `fix_catches_up_a_stalled_station`
    /// with skips: it catches up (cushion 0: as L26-FIX), no block is dropped
    /// at the cap, the cuts are few (at most one per 250 ms unless forced) and
    /// never above 40 ms. With the adaptive cushion the cluster raises it (more
    /// substitutes while it holds) and it is released again.
    #[test]
    fn yastik_catches_up_with_few_skips() {
        let secs = 60.0;
        let sched = vec![(10_000.0, 10_400.0, 150.0)];
        let cfg = rcfg(4, 4, secs, 4, Pacing::Even);
        let mut built = DeadlineCfg::recommended(Vec::new());
        built.max_stale = u64::MAX;
        built.visible_only = true;
        built.audio = vec![true; 4];
        built.arm_gate = true;
        for mode in [CushionMode::Fixed(0), CushionMode::Adaptive(CushionParams::APP)] {
            let new = DeadlineCfg { lag_arm: true, lag_no_starve: true, audio_skip: true, cushion: mode, ..built.clone() };
            let (mut u, mut d) = room(3, 10.0, &sched, 6);
            let x = run_deadline(&cfg, &new, &mut u, &mut d);
            let sx = &x.stations[3];
            assert!(sx.armed_at.is_some());
            if mode == CushionMode::Fixed(0) {
                assert!(sx.substituted < 400, "{}", sx.substituted);
            } else {
                // measured: +2 at the cluster, 0 again after ~20 s of calm
                assert!(sx.cushion_changes >= 2 && sx.cushion_share[0] > 0.3, "{:?} {:?}", sx.cushion_changes, sx.cushion_share);
            }
            assert_eq!(sx.audio_dropped_frames, 0, "{:?}", mode);
            assert!(sx.skip_cuts > 0 && sx.skip_cuts as f64 <= secs * 4.0 + sx.skip_forced as f64);
            assert!(sx.skip_frames <= sx.skip_cuts as f64 * skip::MAX);
            for s in 0..3 {
                assert!(x.stations[s].speed > 0.995 && x.stations[s].substituted < 50, "{:?}", x.stations[s]);
            }
            assert!(x.relay_speed <= 1.0001, "{}", x.relay_speed);
            assert_eq!((x.seq_asserts, x.seq_errors, x.subst_seed_bad, x.all_substitute_sets), (0, 0, 0, 0));
        }
    }

    /// Everyone held at once (a hiccup between the relay and every station):
    /// no deadline starts while no input arrives, nothing is composed from
    /// substitutes alone, and the room simply waits.
    #[test]
    fn nobody_arrives_the_room_waits() {
        let secs = 30.0;
        let mut rng = Rng::new(11);
        let mut ups: Vec<Box<dyn DelayModel>> = Vec::new();
        let mut downs: Vec<Box<dyn DelayModel>> = Vec::new();
        let hold = vec![(5_000.0, 5_300.0, 600.0), (15_000.0, 15_200.0, 400.0)];
        for _ in 0..4 {
            ups.push(Box::new(SpikyLink::new(&mut rng, 15.0, 0.0, hold.clone(), 1.0)));
            downs.push(Box::new(SpikyLink::new(&mut rng, 15.0, 0.0, Vec::new(), 0.0)));
        }
        let cfg = ReplayCfg { phases: Some(vec![0.0; 4]), ..rcfg(4, 4, secs, 1, Pacing::Even) };
        let r = run_deadline(&cfg, &DeadlineCfg::recommended(vec![30.0; 4]), &mut ups, &mut downs);
        assert_eq!(r.all_substitute_sets, 0);
        assert_eq!(r.sets_by_deadline, 0, "{:?}", r);
        assert!(r.stations.iter().all(|s| s.substituted == 0 && s.longest_freeze > 10));
        assert_eq!((r.seq_asserts, r.seq_errors), (0, 0));
    }

    #[test]
    fn substitute_recipe() {
        let last = model_record(2, 0x0F, 40, 0x0011);
        let src = model_record(0, 0x0F, 77, 0x0040);
        let r = late_record(&last, &src, 0x0011).unwrap();
        assert_eq!(&r[0..8], &K1_TP_RELEASED);
        assert_eq!(u16::from_le_bytes([r[8], r[9]]), 0x0011);
        assert_eq!(r[0x0A], 0x09);
        assert_eq!(r[0x0B], 0);
        assert_eq!(&r[0x0C..0x10], &seed_of(77).to_le_bytes());
        assert!(r[0x10..].iter().all(|&b| b == 0));
        // the host's flag2 stays
        let host = model_record(0, 0x0F, 40, 0);
        assert_eq!(late_record(&host, &src, 0).unwrap()[0x0B], 0x0F);
        // C-DOKUNMA: from a touching record (its TP block repeated), but never
        // from a messaging or barrier record
        let t = touch_record(last, 9);
        let rt = late_record(&t, &src, 0).unwrap();
        assert_eq!(&rt[0..8], &t[0..8]);
        assert_eq!(rt[0x0A], 0x09);
        assert!(substitutable(&t) && !substitutable_b15(&t));
        for bit in [0x02u8, 0x04] {
            let mut m = last;
            m[0x0A] |= bit;
            assert!(late_record(&m, &src, 0).is_none());
        }
        let mut msg = src;
        msg[0x0A] |= 0x02;
        assert!(!set_allows_substitute(&[&msg[..]]));
        assert!(set_allows_substitute(&[&src[..]]));
    }

    #[test]
    fn carry_rules() {
        // a press hidden while released: shown once, then gone
        let mut p = KEY_A;
        assert_eq!(apply_carry(Carry::Press, 0, 0, &mut p), KEY_A);
        assert_eq!(p, 0);
        // shown naturally: pending clears
        let mut p = KEY_A;
        assert_eq!(apply_carry(Carry::Full, KEY_A, 0, &mut p), KEY_A);
        assert_eq!(p, 0);
        // hidden behind a held A: Press loses it, Full shows release then press
        let mut p = KEY_A;
        assert_eq!(apply_carry(Carry::Press, KEY_A, KEY_A, &mut p), KEY_A);
        assert_eq!(p, 0);
        let mut p = KEY_A;
        let k1 = apply_carry(Carry::Full, KEY_A, KEY_A, &mut p);
        assert_eq!((k1, p), (0, KEY_A));
        let k2 = apply_carry(Carry::Full, KEY_A, k1, &mut p);
        assert_eq!((k2, p), (KEY_A, 0));
        // Off never changes keys
        let mut p = KEY_A | KEY_B;
        assert_eq!(apply_carry(Carry::Off, 0x10, 0, &mut p), 0x10);
        assert_eq!(p, 0);
    }

    #[test]
    fn edge_matching() {
        assert_eq!(match_edges(&[5, 20], &[5, 21], 3), (2, 0, 0, 1));
        assert_eq!(match_edges(&[5, 20], &[30], 3), (0, 2, 1, 0));
        assert_eq!(match_edges(&[5, 6], &[7], 3), (1, 1, 0, 2));
        assert_eq!(edges(&[0, 1, 1, 0, 1], 1), vec![1, 4]);
    }
}
