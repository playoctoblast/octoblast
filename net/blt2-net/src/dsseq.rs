//! Server-side DataSharing sequencer (PLAN §3.6), one per room and ds_epoch.
//!
//! - **Opening:** sets 0..L-1 are composed empty when the parent opens.
//! - **Members:** the parent plus the stations associated in the current
//!   bss_epoch that are in aidBitmap (membership follows association, as
//!   on the console). Members at open: K_s = 0, J_s = L. A station
//!   joining when the newest set is N: K_s = N+1, J_s = K_s + L. Its i-th
//!   input lands in set J_s + i; it receives sets from K_s.
//! - **Composing:** set n is composed only when every member with J_s <= n
//!   has supplied input n - J_s (no partial sets, I2). Members with J_s > n
//!   are simply not due yet.
//! - **Loss of a member halts** the sequencer for everyone (no partial set
//!   is ever composed after it).
//! - **Delivery:** the last [`RESEND_WINDOW`] (64) sets are kept for resend.
//!
//! Invariants checked here (counted in [`SeqAsserts`]; `strict` panics):
//! - I1 equal lag: J_s - K_s == L for every member, and input i of station s
//!   may only arrive after set K_s + i exists (a station cannot consume a
//!   set that was never composed).
//! - I2 no partial set: the composed recv bitmap equals the set of members
//!   with J_s <= n.
//! - I3 no duplicated or dropped input: input i of s goes into exactly set
//!   J_s + i, exactly once; a re-sent input with different bytes is a
//!   violation.
//! - I4 identical stream: guaranteed structurally (one composer, sets are
//!   immutable once composed; stations verify hashes in netprobe).
//!
//! K1 (PLAN §8.1 K1 entry, 2.0 ruling 29; `docs/WP4_K1.md` in the 2.0 tree):
//! [`Sequencer::set_statue`] turns a lost **child** member into a "statue"
//! instead of halting. Its slot stays in every set (the member set and the
//! recv bitmap do not change); from its first missing input on, the
//! sequencer builds its record itself from the **parent's record of the
//! same set** (the virtual-child recipe): first
//! [`K1_RELEASE_RECORDS`] records with the touch released (exactly what an
//! idle DS sends: TP {0, 0, touch 0, validity 3}, flag bit0 set), then the
//! neutral record (no TP data, flag bit0 clear); always no keys, flag2 0,
//! flag = 0x08 | the parent's bits 1 and 2 (message, start barrier), the
//! parent's RNG word, and the parent's message when its bit1 is set. Only a
//! 32-byte record (BLT2's `BLWirelessPlayer`) can be a statue.
//!
//! V22 online party (`docs/V22_PARTY_NET.md`): a member can be *driven by
//! an owner aid* ([`Sequencer::set_driven`]): a virtual station of the
//! owner's device that never sends inputs. Its record of set n is
//! [`party_record`]`(host_n, keys)` -- the K1 released-touch recipe from the
//! parent's record of the same set, with the keys at +0x08 (the Y1 virtual
//! child of `app20/session/party.cpp`) -- where keys = the owner's
//! PARTY_INPUT for its input n - J_owner, or 0 while n < J_owner. The keys
//! of owner input i are fixed when that DS input is accepted
//! ([`Sequencer::add_party_keys`] before it); missing keys are 0 and counted
//! (`party_keys_missing`), so the stream never depends on arrival order and
//! never waits for keys. When the owner becomes a statue its driven members
//! become statues in the same step.
//!
//! U3I-7 (mid-session L raise, PLAN §3.6 "Changing L mid-match"):
//! [`Sequencer::raise_l`] adds k to L while the session runs by composing k
//! sets in which **every** slot is absent, then moving every member's J
//! (and so the input -> set mapping) k sets later. The game skips an absent
//! slot (its GetSharedDataAddress is NULL), so for those k sets every
//! station ticks with each member's previous record repeated -- the same
//! sets everywhere (one composer, I4), every pairwise RNG word still equal.
//! It is done only at an *idle point* ([`Sequencer::newest_is_idle`]): the
//! newest set holds every member's record and none carries keys, a pressed
//! touch, a message (bit1) or an RNG-sync request (bit2), so the repeated
//! records are "nobody pressed anything" and nothing is replayed or
//! invented. K stays, so J - K = L holds with the new L (I1); no input is
//! dropped or duplicated (I3). Stations need not know: each consumes one
//! set per Step and sends one input per consumed set, exactly as before.
//!
//! U3I-7 round mode (PLAN §8.1 ruling 53) also lowers L by one, the mirror
//! of a one-set raise: [`Sequencer::arm_lower`] at an idle point (the newest
//! set N idle, every member due) arms set N+1. When every input due in N+1
//! is there, and each of them is idle too, those inputs (one per member,
//! all produced at the same consumed set, so at the same game tick) are
//! *dropped* and every member's J moves one set earlier: set N+1 is then
//! composed from the inputs that would have gone into N+2. The game sees
//! idle (N) -> the next real records, i.e. one "nobody pressed anything"
//! tick fewer, and every edge (press, release, message, RNG-sync request)
//! is kept because the dropped records and the set before them are all
//! idle. I1 holds with the new L (K stays, J - K = L - 1); I3 holds for
//! every composed input, and the dropped indices are exactly the armed
//! ones, counted in `l_lower_inputs` (a re-send of a dropped input is
//! checked against its hash like any composed input). If any input due in
//! N+1 is not idle, or a member is not due (a late join since), the
//! lowering is cancelled and N+1 is composed as usual. Every station gets
//! the same sets (one composer, I4); causality holds because the input
//! that now lands in N+1 follows the consumption of set N + 2 - L_old <= N.
//!
//! V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2, §11; stage 2):
//! [`Sequencer::set_host_statue`] turns the **parent** (aid 0) into a *host
//! statue* when the relay has lost it while the session runs. Aid 0 stays a
//! member; its contiguous received inputs are still composed, inputs past a
//! gap are dropped, and from then on its record of set n is
//! [`host_statue_record`]`(lead_n, released, flag2)`: the K1 recipe from the
//! record of the *lead* of set n with +0x0B (flag2) frozen at the member
//! set | 1 (so every child's prologue check `WLWork[0] & ~slot0.flag2`
//! stays 0). The lead of set n is the lowest-aid member that is neither a
//! statue nor driven and is due in set n (J_s <= n); with no late joiner
//! that is simply the lowest live aid. K1 child statues and V22 driven
//! members take their recipe from the same lead (with aid 0 real the lead
//! is always aid 0, so every recipe is byte for byte what it was before).
//! The parent's own driven stations become statues in the same step. Under a
//! host statue a child can become a K1 statue only while another live member
//! remains (otherwise no record would ever source the statues again).

use std::collections::{BTreeMap, VecDeque};

use crate::proto::wire::{DS_DATA_MAX, MAX_AID};
use crate::rng::hash64;

/// B15 late fill (PLAN §8.1 ruling 103; `docs/v31/w1_B15_design.md`): off
/// unless [`Sequencer::enable_late`] is called (the relay's `--late-fill`).
#[path = "dsseq_late.rs"]
pub mod late;

pub const RESEND_WINDOW: u64 = 64;
/// Inputs further than this ahead of composition are refused.
pub const INPUT_WINDOW: u64 = 64;
/// Native DataSharing lag (no added input delay).
pub const L_MIN: u32 = 2;
/// Protocol / sequencer bound of L: 150 ms of own-input delay (9 x 16.7
/// ms), the ceiling first recorded in PLAN §8 (Q2). Clients, replays, a
/// fixed `--l N`, `--l-max N` and the 2.2 r1d relay all rely on it, so it
/// stays 9. The automatic rule's default ceiling is lower:
/// [`L_AUTO_MAX_DEFAULT`].
pub const L_MAX: u32 = 9;
/// Default ceiling of automatic L (PLAN §8.1 ruling 92, 4 Nov 2026: "83
/// kalsın"): 83 ms of own-input delay (5 x 16.7 ms) on every v3 relay when
/// `--l-max` is not given. Beyond it the game waits (stalls) briefly
/// rather than adding more delay, as before. `--l-max N` still accepts
/// L_MIN..=L_MAX.
pub const L_AUTO_MAX_DEFAULT: u32 = 5;

/// K1: record length of BLT2's DataSharing record (`BLWirelessPlayer`).
pub const K1_RECORD_LEN: usize = 32;
/// K1: statue records sent with the touch released before the neutral
/// recipe (PLAN M8 close-out K1 detail: at least one; a dropped player's
/// sticky touch "hold" is read in the rematch menus).
pub const K1_RELEASE_RECORDS: u32 = 8;
/// K1: the TP block of an idle DS (x 0, y 0, touch 0, validity 3), as every
/// real station sends it while nothing touches the screen (layer-C traces).
pub const K1_TP_RELEASED: [u8; 8] = [0, 0, 0, 0, 0, 0, 3, 0];

/// V22: a virtual station's record of one set (the Y1 recipe): the K1
/// released-touch record from the parent's record of the same set with the
/// station's raw DS keys (mask 0x2FFF) little-endian at +0x08.
pub fn party_record(host: &[u8], keys: u16) -> Vec<u8> {
    let mut r = k1_statue_record(host, true);
    if host.len() >= K1_RECORD_LEN {
        let k = keys & crate::proto::wire::PARTY_KEY_MASK;
        r[0x08..0x0A].copy_from_slice(&k.to_le_bytes());
    }
    r
}

/// 3.7 M-DONUS (RJ-TOUCH, H-102): the "no touch" value of a returning station's touch for one set
/// ([`crate::spect_wire::REJOIN_TOUCH_TAG`]); any other value is the DS bottom-screen point `x | y << 8` (y < 192).
pub const REJOIN_TOUCH_NONE: u16 = 0xFFFF;

/// 3.7 M-DONUS (RJ-TOUCH): the point of a returning station's touch value, None when it does not touch (or is malformed:
/// y outside the 192 rows of the bottom screen).
pub fn rejoin_touch_point(t: u16) -> Option<(u16, u16)> {
    let (x, y) = (t & 0xFF, t >> 8);
    (t != REJOIN_TOUCH_NONE && y < 192).then_some((x, y))
}

/// 3.7 M-DONUS (RJ-TOUCH): a driven seat's record (party recipe, TP released) with the returning station's touch: the TP
/// block becomes the touching one a real station sends (x u16, y u16, touch 1, validity 0, flag bit 0 set), the rest stays.
/// `t` not touching: the record unchanged.
pub fn apply_rejoin_touch(r: &mut [u8], t: u16) -> bool {
    let Some((x, y)) = rejoin_touch_point(t) else { return false };
    if r.len() < K1_RECORD_LEN {
        return false;
    }
    r[0..2].copy_from_slice(&x.to_le_bytes());
    r[2..4].copy_from_slice(&y.to_le_bytes());
    r[4..6].copy_from_slice(&1u16.to_le_bytes());
    r[6..8].copy_from_slice(&0u16.to_le_bytes());
    r[0x0A] |= 0x01;
    true
}

/// U3I-7: a 32-byte BLT2 record that asks nothing of the game when it is
/// repeated: no key (mask 0x2FFF), no message (flag bit1), no RNG-sync /
/// start-barrier request (bit2), and its TP block, if written (bit0), not
/// touching (+0x04 = 0).
pub fn record_is_idle(r: &[u8]) -> bool {
    if r.len() < K1_RECORD_LEN {
        return false;
    }
    let keys = u16::from_le_bytes([r[0x08], r[0x09]]) & crate::proto::wire::PARTY_KEY_MASK;
    let flag = r[0x0A];
    let touch = u16::from_le_bytes([r[0x04], r[0x05]]);
    keys == 0 && flag & 0x06 == 0 && (flag & 0x01 == 0 || touch == 0)
}

/// K1: the statue's record for one set, built from the parent's record of
/// the same set (`host`, 32 bytes). `released`: TP released + flag bit0;
/// otherwise the neutral recipe (TP zero, bit0 clear).
pub fn k1_statue_record(host: &[u8], released: bool) -> Vec<u8> {
    let mut r = vec![0u8; K1_RECORD_LEN];
    if host.len() < K1_RECORD_LEN {
        return r;
    }
    let mut flag = 0x08 | (host[0x0A] & 0x06);
    if released {
        r[0..8].copy_from_slice(&K1_TP_RELEASED);
        flag |= 0x01;
    }
    // +0x08 button: 0 (no keys); +0x0B flag2: 0 (children leave it 0)
    r[0x0A] = flag;
    r[0x0C..0x10].copy_from_slice(&host[0x0C..0x10]);
    if host[0x0A] & 0x02 != 0 {
        r[0x10..0x20].copy_from_slice(&host[0x10..0x20]);
    }
    r
}

/// V3-HOSTMIG F2: the host statue's record (aid 0) for one set, built from
/// the lead's record of the same set (`src`): the K1 statue recipe
/// ([`k1_statue_record`]) with +0x0B flag2 = `flag2` (the member set | 1,
/// frozen when the statue was made).
pub fn host_statue_record(src: &[u8], released: bool, flag2: u8) -> Vec<u8> {
    let mut r = k1_statue_record(src, released);
    if src.len() >= K1_RECORD_LEN {
        r[0x0B] = flag2;
    }
    r
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum HaltReason {
    MemberLost(u8),
    Closed,
    Assert(&'static str),
}

#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct SeqAsserts {
    pub i1: u64,
    pub i2: u64,
    pub i3: u64,
}

impl SeqAsserts {
    pub fn total(&self) -> u64 {
        self.i1 + self.i2 + self.i3
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
pub struct SeqStats {
    pub inputs_rx: u64,
    pub inputs_dup: u64,
    pub inputs_buffered_ooo: u64,
    pub inputs_refused: u64,
    pub sets_composed: u64,
    pub late_joins: u64,
    /// K1: members turned into statues, and records the sequencer built
    /// for them (released-touch records are a subset).
    #[serde(default)]
    pub statues: u64,
    #[serde(default)]
    pub statue_records: u64,
    #[serde(default)]
    pub statue_released: u64,
    /// V22: members driven by an owner, records built for them, PARTY_INPUT
    /// keys taken, owner inputs whose keys were missing (0 used), keys that
    /// came after their input / too far ahead (dropped). Absent while 0.
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_driven: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_records: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_keys_rx: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_keys_missing: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_keys_late: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub party_keys_refused: u64,
    /// U3I-7: mid-session L raises and the all-absent sets they inserted
    /// (absent while 0).
    #[serde(default, skip_serializing_if = "is_zero")]
    pub l_raises: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub l_raise_sets: u64,
    /// U3I-7 round mode: L lowered by one, the idle inputs dropped for it,
    /// and armed lowerings cancelled (an input due in the armed set was not
    /// idle, or a member was not due). Absent while 0.
    #[serde(default, skip_serializing_if = "is_zero")]
    pub l_lowers: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub l_lower_inputs: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub l_lower_cancelled: u64,
    /// V3-HOSTMIG F2: aid 0 made a host statue (0 or 1 per session), the
    /// records built for it, and lead changes seen while composing under
    /// it. Absent while 0.
    #[serde(default, skip_serializing_if = "is_zero")]
    pub host_statues: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub host_statue_records: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub host_lead_changes: u64,
    /// BOT-1: seats taken by newcomers ([`Sequencer::take_seat`]) and records built with [`TAKEOVER_MARK`]. Absent
    /// while 0.
    #[serde(default, skip_serializing_if = "is_zero")]
    pub take_seats: u64,
    #[serde(default, skip_serializing_if = "is_zero")]
    pub take_marked: u64,
}

fn is_zero(v: &u64) -> bool {
    *v == 0
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SeqError {
    Halted,
    NotMember,
    NotInBitmap,
    AlreadyMember,
    BadLength,
    OutOfWindow,
    /// K1: the parent cannot be a statue, nor a non-BLT2 record length.
    StatueNotSupported,
    /// U3I-7: no L raise here (not an idle point, above L_MAX, k = 0).
    RaiseRefused,
    /// U3I-7 round mode: no lowering here (not an idle point, L at L_MIN,
    /// one already armed).
    LowerRefused,
}

/// U3I-7 round mode: what became of an armed lowering
/// ([`Sequencer::arm_lower`], [`Sequencer::take_lower_outcome`]).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LowerOutcome {
    /// L went from `from` to `to` at set `n`; `dropped` idle inputs (one per
    /// member) were left out.
    Done { n: u64, from: u32, to: u32, dropped: u32 },
    /// The inputs due in set `n` were not all idle (or a member was not
    /// due): nothing changed.
    Cancelled { n: u64 },
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ComposedSet {
    pub n: u64,
    pub recv_bitmap: u16,
    pub data: Vec<u8>,
    pub hash: u64,
}

pub fn set_hash(n: u64, recv_bitmap: u16, data: &[u8]) -> u64 {
    let mut b = Vec::with_capacity(10 + data.len());
    b.extend_from_slice(&n.to_le_bytes());
    b.extend_from_slice(&recv_bitmap.to_le_bytes());
    b.extend_from_slice(data);
    hash64(&b)
}

#[derive(Clone, Debug)]
struct MemberDs {
    k: u64,
    j: u64,
    /// Inputs composed so far (= next input index to compose).
    composed: u64,
    /// Smallest input index not yet received (contiguous).
    recv_next: u64,
    /// Received, not yet composed inputs.
    pending: BTreeMap<u64, Vec<u8>>,
    /// Hashes of recently composed inputs, for I3 duplicate checks.
    recent: VecDeque<(u64, u64)>,
    /// K1: Some = statue; the released-touch records still to send.
    statue: Option<u32>,
    /// V22: Some((owner aid, key index)) = driven by that owner.
    driven: Option<(u8, u8)>,
}

/// V22: an owner's PARTY_INPUT keys (nv per input): received, and fixed at
/// the acceptance of the owner's DS input of the same index.
#[derive(Clone, Debug, Default)]
struct PartyOwner {
    nv: u8,
    keys: BTreeMap<u64, Vec<u16>>,
    fixed: BTreeMap<u64, Vec<u16>>,
}

pub struct Sequencer {
    pub l: u32,
    pub data_len: usize,
    pub aid_bitmap: u16,
    pub strict: bool,
    members: [Option<MemberDs>; 8],
    next_n: u64,
    ring: VecDeque<ComposedSet>,
    halted: Option<HaltReason>,
    pub asserts: SeqAsserts,
    pub stats: SeqStats,
    party: [Option<PartyOwner>; 8],
    /// U3I-7 round mode: the set a lowering is armed for, and the outcome
    /// of the last one (for the relay to report).
    lower_at: Option<u64>,
    lower_outcome: Option<LowerOutcome>,
    /// V3-HOSTMIG F2: Some(frozen flag2) while aid 0 is a host statue; then
    /// every statue / driven recipe takes the lead of the set as its source
    /// ([`Sequencer::recipe_src`]).
    host_flag2: Option<u8>,
    /// V3-HOSTMIG F2: the lead of the newest set built under a host statue
    /// (to count lead changes).
    last_lead: Option<u8>,
    /// B15: Some = late fill on ([`late`]).
    late: Option<Box<late::LateFill>>,
    /// REJOIN-1 (`docs/v35/REJOIN-1.md`; the relay's `--rejoin on`, off by default): the statue seats driven by a
    /// returning station, by aid. Empty = byte for byte the sequencer before it.
    rejoin: BTreeMap<u8, Rejoin>,
    /// BOT-1: (aid, owner) of every takeover that became done since the last [`Sequencer::take_done`]
    take_done: Vec<(u8, u64)>,
}

/// REJOIN-1: the statue seat `aid` driven by the returning station's session `owner` from set `from` on. Its record
/// of set n >= from is the party recipe with the station's keys: [`party_record`]`(src_n, keys[n])` for a child,
/// [`host_statue_record`]`(src_n, true, flag2)` with the keys at +0x08 for aid 0 under a host statue. Missing keys = the previous keys for at most [`REJOIN_REPEAT_MAX`] records, then 0 (3.6):
/// the stream never waits for the returning station. Keys arrive keyed by the SET they go into and are taken only while
/// that set's statue record is not built yet (first copy wins), so every station gets the same sets (one composer,
/// I4). The seat stays a statue for the room's bookkeeping (K1 / host statue unchanged); only its record bytes change.
#[derive(Clone, Debug, Default, serde::Serialize)]
pub struct Rejoin {
    pub aid: u8,
    pub owner: u64,
    pub from: u64,
    #[serde(skip)]
    keys: BTreeMap<u64, u16>,
    /// keys taken / arrived after their set's record was built / outside the window / records built from `from` on
    /// (and those with keys != 0)
    pub rx: u64,
    pub late: u64,
    pub refused: u64,
    pub records: u64,
    pub records_keys: u64,
    pub first_keys_n: Option<u64>,
    /// the newest set whose record this drive built
    pub last_n: Option<u64>,
    /// 3.6 A-YERINE-GEC (H-108): records built with no keys of the station for their set (none arrived in time), and of
    /// those the ones that repeated the station's previous keys ([`REJOIN_REPEAT_MAX`]); absent while 0
    #[serde(skip_serializing_if = "is_zero")]
    pub missing: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub repeated: u64,
    /// the keys of the newest record built from the station's own keys, and the missing records since it
    #[serde(skip)]
    last_key: u16,
    #[serde(skip)]
    gap: u64,
    /// BOT-1 (`docs/v35/BOT-1.md`): a newcomer takes this computer player's seat ([`Sequencer::take_seat`]); its
    /// records carry [`TAKEOVER_MARK`] at +0x0B until `done` (the parent's flag2 names the seat).
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub takeover: bool,
    #[serde(skip_serializing_if = "std::ops::Not::not")]
    pub done: bool,
    /// records still marked after `done` ([`TAKEOVER_TAIL`]: the stations add the seat to their member byte on a marked
    /// set whose parent flag2 names it)
    #[serde(skip)]
    tail: u8,
    /// 3.7 M-DONUS (RJ-TOUCH): the station's touch per set (taken like the keys), the touch of the newest record built with
    /// its own input (None = released), touch values taken and records built touching; absent while 0
    #[serde(skip)]
    touch: BTreeMap<u64, u16>,
    #[serde(skip)]
    last_touch: Option<u16>,
    #[serde(skip_serializing_if = "is_zero")]
    pub touch_rx: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub records_touch: u64,
}

/// BOT-1: marked records after the first set whose parent flag2 names the seat (every station adds the seat to its member
/// byte on the first such set it consumes; the tail only covers a frame that consumed two sets).
pub const TAKEOVER_TAIL: u8 = 8;

/// BOT-1 (`docs/v35/BOT-1.md`): +0x0B of a computer player's seat record while a newcomer waits for it (and for
/// [`TAKEOVER_TAIL`] sets after the parent's flag2 named it). A child's
/// record always has 0 there (only the parent's carries flag2), and the game ignores the records of an aid that is not
/// in its member set, so in a room without BOT-1 no set ever carries it. Every station (players, spectators, returning
/// stations, replays, server replays) reads it from the set stream at a round's Results screen and then makes the seat
/// a human one (app20/session/emu_session.cpp `botseat_after_frame`): the event is in the stream itself.
pub const TAKEOVER_MARK: u8 = 0xB1;

/// REJOIN-1: keys for sets more than this ahead of the next statue record to build are refused.
pub const REJOIN_KEYS_AHEAD: u64 = INPUT_WINDOW * 4;

/// 3.6 A-YERINE-GEC (H-108): a driven seat's record whose set got no keys of the station in time repeats the station's
/// previous keys for at most this many records in a row (200 ms), then 0, as a normal seat's late input repeats its
/// previous record's keys (B15 late fill): a held direction does not stop for a late datagram, a station that went silent
/// does not walk on for long (its drive ends with K1's ~4.5 s). Every station gets the same records (one composer, I4).
pub const REJOIN_REPEAT_MAX: u64 = 12;

impl Sequencer {
    /// Open with lag `l`. `aid_bitmap` is the DataSharing aidBitmap
    /// including the parent bit; `initial` are the aids associated now.
    /// Returns the sequencer and the L empty start sets.
    pub fn open(
        l: u32,
        aid_bitmap: u16,
        data_len: usize,
        initial: &[u8],
        strict: bool,
    ) -> (Sequencer, Vec<ComposedSet>) {
        assert!(l >= 1 && l <= 16);
        assert!(data_len >= 1 && data_len <= DS_DATA_MAX);
        let mut s = Sequencer {
            l,
            data_len,
            aid_bitmap: aid_bitmap | 1,
            strict,
            members: Default::default(),
            next_n: 0,
            ring: VecDeque::new(),
            halted: None,
            asserts: SeqAsserts::default(),
            stats: SeqStats::default(),
            party: Default::default(),
            lower_at: None,
            lower_outcome: None,
            host_flag2: None,
            last_lead: None,
            late: None,
            rejoin: BTreeMap::new(),
            take_done: Vec::new(),
        };
        for &a in initial {
            if a <= MAX_AID && s.aid_bitmap & (1 << a) != 0 && s.members[a as usize].is_none() {
                s.members[a as usize] = Some(MemberDs {
                    k: 0,
                    j: l as u64,
                    composed: 0,
                    recv_next: 0,
                    pending: BTreeMap::new(),
                    recent: VecDeque::new(),
                    statue: None,
                    driven: None,
                });
            }
        }
        s.check_i1();
        let out = s.compose();
        debug_assert_eq!(out.len() as u32, l);
        (s, out)
    }

    fn violation(&mut self, which: u8, what: &'static str) {
        match which {
            1 => self.asserts.i1 += 1,
            2 => self.asserts.i2 += 1,
            _ => self.asserts.i3 += 1,
        }
        if self.strict {
            panic!("DataSharing invariant I{} violated: {}", which, what);
        }
        // A violated invariant means the stream can no longer be trusted:
        // stop composing (the game would error out anyway).
        if self.halted.is_none() {
            self.halted = Some(HaltReason::Assert(what));
        }
    }

    fn check_i1(&mut self) {
        let l = self.l as u64;
        let bad = self
            .members
            .iter()
            .flatten()
            .any(|m| m.j.checked_sub(m.k) != Some(l));
        if bad {
            self.violation(1, "J_s - K_s != L");
        }
    }

    pub fn is_halted(&self) -> bool {
        self.halted.is_some()
    }

    pub fn halt_reason(&self) -> Option<&HaltReason> {
        self.halted.as_ref()
    }

    pub fn halt(&mut self, r: HaltReason) {
        if self.halted.is_none() {
            self.halted = Some(r);
        }
    }

    /// Newest composed set index.
    pub fn newest(&self) -> Option<u64> {
        self.next_n.checked_sub(1)
    }

    pub fn next_n(&self) -> u64 {
        self.next_n
    }

    pub fn members_bitmap(&self) -> u16 {
        let mut b = 0u16;
        for (a, m) in self.members.iter().enumerate() {
            if m.is_some() {
                b |= 1 << a;
            }
        }
        b
    }

    pub fn member_kj(&self, aid: u8) -> Option<(u64, u64)> {
        self.members
            .get(aid as usize)?
            .as_ref()
            .map(|m| (m.k, m.j))
    }

    /// Next input index the server needs from `aid` (cumulative ack).
    pub fn input_ack(&self, aid: u8) -> Option<u64> {
        let m = self.members.get(aid as usize)?.as_ref()?;
        // B15: real receipt only (not past a substitute's missing input)
        Some(self.late.as_deref().map_or(m.recv_next, |l| l.ack(aid, m.recv_next)))
    }

    pub fn get(&self, n: u64) -> Option<&ComposedSet> {
        let first = self.ring.front()?.n;
        if n < first {
            return None;
        }
        self.ring.get((n - first) as usize)
    }

    /// Oldest set still available for resend.
    pub fn oldest_kept(&self) -> Option<u64> {
        self.ring.front().map(|s| s.n)
    }

    /// U3I-7: the newest set is a point where [`Sequencer::raise_l`] may
    /// insert all-absent sets: past the L start sets, every member due and
    /// present in it, BLT2 records only, and every record idle
    /// ([`record_is_idle`]).
    pub fn newest_is_idle(&self) -> bool {
        if self.halted.is_some() || self.data_len != K1_RECORD_LEN {
            return false;
        }
        let Some(nw) = self.newest() else {
            return false;
        };
        if nw < self.l as u64 {
            return false;
        }
        let Some(set) = self.get(nw) else {
            return false;
        };
        if self.members.iter().flatten().any(|m| m.j > nw) || set.recv_bitmap != self.members_bitmap() {
            return false;
        }
        set.data.chunks(self.data_len).all(record_is_idle)
    }

    /// U3I-7: raise L by `k` while the session runs (module doc): k sets
    /// with every slot absent, then every member's J moves k later. Only at
    /// an idle point and never above [`L_MAX`]. Returns the inserted sets
    /// and the ones the inputs already received now complete.
    pub fn raise_l(&mut self, k: u32) -> Result<Vec<ComposedSet>, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if k == 0 || self.l + k > L_MAX || !self.newest_is_idle() {
            return Err(SeqError::RaiseRefused);
        }
        // an armed lowering does not survive a raise
        if let Some(n) = self.lower_at.take() {
            self.stats.l_lower_cancelled += 1;
            self.lower_outcome = Some(LowerOutcome::Cancelled { n });
        }
        let mut out = Vec::new();
        for _ in 0..k {
            let n = self.next_n;
            let set = ComposedSet {
                n,
                recv_bitmap: 0,
                data: Vec::new(),
                hash: set_hash(n, 0, &[]),
            };
            self.ring.push_back(set.clone());
            if self.ring.len() > RESEND_WINDOW as usize {
                self.ring.pop_front();
            }
            self.next_n += 1;
            self.stats.sets_composed += 1;
            out.push(set);
        }
        for m in self.members.iter_mut().flatten() {
            m.j += k as u64;
        }
        self.l += k;
        self.stats.l_raises += 1;
        self.stats.l_raise_sets += k as u64;
        self.check_i1();
        out.extend(self.compose());
        Ok(out)
    }

    /// U3I-7: some member's input is received but not composed yet (a set
    /// waits for another member). False while every station has stopped
    /// at the same point -- the game's own pause between rounds -- and
    /// true while a held link keeps one member behind the others.
    pub fn inputs_pending(&self) -> bool {
        self.members.iter().flatten().any(|m| !m.pending.is_empty())
    }

    /// U3I-7 round mode: arm a lowering of L by one at the next set (module
    /// doc). Only at an idle point ([`Sequencer::newest_is_idle`]), above
    /// [`L_MIN`] and with none armed. Returns the armed set index; the
    /// result comes with the composition of that set
    /// ([`Sequencer::take_lower_outcome`]).
    pub fn arm_lower(&mut self) -> Result<u64, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if self.l <= L_MIN || self.lower_at.is_some() || !self.newest_is_idle() {
            return Err(SeqError::LowerRefused);
        }
        self.lower_at = Some(self.next_n);
        Ok(self.next_n)
    }

    /// The set a lowering is armed for, if any.
    pub fn lower_armed(&self) -> Option<u64> {
        self.lower_at
    }

    /// The outcome of the last armed lowering (once).
    pub fn take_lower_outcome(&mut self) -> Option<LowerOutcome> {
        self.lower_outcome.take()
    }

    /// The armed lowering at set `n` (compose, every due input present):
    /// drop the inputs due in `n` and move every J one set earlier when they
    /// are all idle and every member is due; otherwise cancel. True when L
    /// was lowered (set `n` must then be composed again with the new J).
    fn try_lower(&mut self, n: u64) -> bool {
        self.lower_at = None;
        let mut ok = self.l > L_MIN && self.data_len == K1_RECORD_LEN;
        for m in self.members.iter().flatten() {
            if !ok {
                break;
            }
            ok = m.j <= n && m.pending.get(&(n - m.j)).map_or(false, |d| record_is_idle(d));
        }
        if !ok {
            self.stats.l_lower_cancelled += 1;
            self.lower_outcome = Some(LowerOutcome::Cancelled { n });
            return false;
        }
        let mut dropped = 0u32;
        for m in self.members.iter_mut().flatten() {
            let i = n - m.j;
            let d = m.pending.remove(&i).expect("checked");
            // a re-send of the dropped input is checked like a composed one
            m.recent.push_back((i, hash64(&d)));
            if m.recent.len() > RESEND_WINDOW as usize {
                m.recent.pop_front();
            }
            // K1: a dropped released-touch statue record is sent again
            if let Some(left) = m.statue.as_mut() {
                if d[0x0A] & 0x01 != 0 && *left < K1_RELEASE_RECORDS {
                    *left += 1;
                }
            }
            m.composed = i + 1;
            m.j -= 1;
            dropped += 1;
        }
        let from = self.l;
        self.l -= 1;
        self.stats.l_lowers += 1;
        self.stats.l_lower_inputs += dropped as u64;
        self.lower_outcome = Some(LowerOutcome::Done { n, from, to: self.l, dropped });
        self.check_i1();
        true
    }

    /// A station associated while the sequencer runs (late join).
    pub fn join(&mut self, aid: u8) -> Result<(u64, u64), SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if aid > MAX_AID || self.aid_bitmap & (1 << aid) == 0 {
            return Err(SeqError::NotInBitmap);
        }
        if self.members[aid as usize].is_some() {
            return Err(SeqError::AlreadyMember);
        }
        let k = self.next_n; // newest + 1
        let j = k + self.l as u64;
        self.members[aid as usize] = Some(MemberDs {
            k,
            j,
            composed: 0,
            recv_next: 0,
            pending: BTreeMap::new(),
            recent: VecDeque::new(),
            statue: None,
            driven: None,
        });
        self.stats.late_joins += 1;
        if let Some(l) = self.late.as_deref_mut() {
            l.reset(aid);
        }
        self.check_i1();
        Ok((k, j))
    }

    /// A member disassociated or went silent: halt (never compose a
    /// partial set).
    pub fn leave(&mut self, aid: u8) {
        if aid <= MAX_AID && self.members[aid as usize].is_some() {
            self.halt(HaltReason::MemberLost(aid));
        }
    }

    /// K1: `aid` (a child member) is gone during a running session: keep
    /// it as a statue instead of halting. Its received contiguous inputs
    /// (index < recv_next) are still composed as they are; inputs past a
    /// gap are dropped; from recv_next on the sequencer builds its record
    /// from the parent's record of the same set ([`k1_statue_record`]).
    /// Returns the sets this unblocks.
    pub fn set_statue(&mut self, aid: u8) -> Result<Vec<ComposedSet>, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if aid == 0 || aid > MAX_AID || self.data_len != K1_RECORD_LEN || self.members[0].is_none() {
            return Err(SeqError::StatueNotSupported);
        }
        if self.members[aid as usize].is_none() {
            return Err(SeqError::NotMember);
        }
        // V3-HOSTMIG F2: under a host statue the last live member cannot
        // become a statue too (no lead would be left to build any record)
        if self.host_flag2.is_some() && !self.is_statue(aid) && self.live_count_except(aid) == 0 {
            return Err(SeqError::StatueNotSupported);
        }
        let m = self.members[aid as usize].as_mut().unwrap();
        if m.statue.is_none() {
            let rn = m.recv_next;
            m.pending.retain(|i, _| *i < rn);
            m.statue = Some(K1_RELEASE_RECORDS);
            m.driven = None;
            self.stats.statues += 1;
        }
        // V22: the owner's virtual stations go with it, in the same step
        for a in 1..8usize {
            if let Some(d) = self.members[a].as_mut().filter(|d| d.driven.map_or(false, |x| x.0 == aid)) {
                d.driven = None;
                d.statue = Some(K1_RELEASE_RECORDS);
                self.stats.statues += 1;
            }
        }
        Ok(self.compose())
    }

    /// V22: `owner` (any member aid, the parent included) has `nv` virtual
    /// stations: its PARTY_INPUT keys are taken from now on.
    pub fn set_party_owner(&mut self, owner: u8, nv: u8) {
        if owner <= MAX_AID && nv >= 1 {
            let p = self.party[owner as usize].get_or_insert_with(PartyOwner::default);
            p.nv = nv;
        }
    }

    /// V22: `aid` (a child member that has sent nothing) is a virtual station
    /// driven by `owner`; `idx` is its position in the owner's key order.
    /// `owner` = `NO_AID` (0xFF): an owner without an association, keys 0.
    pub fn set_driven(&mut self, aid: u8, owner: u8, idx: u8) -> Result<Vec<ComposedSet>, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if aid == 0 || aid > MAX_AID || (owner > MAX_AID && owner != crate::proto::wire::NO_AID) || owner == aid || self.data_len != K1_RECORD_LEN {
            return Err(SeqError::StatueNotSupported);
        }
        let m = self.members[aid as usize].as_mut().ok_or(SeqError::NotMember)?;
        if m.statue.is_some() || m.recv_next != 0 || !m.pending.is_empty() {
            return Err(SeqError::AlreadyMember);
        }
        if m.driven.is_none() {
            self.stats.party_driven += 1;
        }
        m.driven = Some((owner, idx));
        Ok(self.compose())
    }

    pub fn is_driven(&self, aid: u8) -> bool {
        self.members
            .get(aid as usize)
            .and_then(|m| m.as_ref())
            .map_or(false, |m| m.driven.is_some())
    }

    /// V22: bitmap of the members driven by an owner.
    pub fn driven_bitmap(&self) -> u16 {
        let mut b = 0u16;
        for (a, m) in self.members.iter().enumerate() {
            if m.as_ref().map_or(false, |m| m.driven.is_some()) {
                b |= 1 << a;
            }
        }
        b
    }

    /// V22: PARTY_INPUT of `owner` for its inputs first_i.. (`nv` keys
    /// each). Keys of an input already accepted are late (ignored), keys
    /// beyond the input window are refused; the first copy of an index wins.
    /// Returns the inputs whose keys were taken. Err(BadLength) on an nv
    /// that is not the owner's (the relay counts it).
    pub fn add_party_keys(&mut self, owner: u8, first_i: u64, nv: u8, keys: &[u16]) -> Result<usize, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        let Some(m) = self.members.get(owner as usize).and_then(|m| m.as_ref()) else {
            return Err(SeqError::NotMember);
        };
        let (composed, recv_next) = (m.composed, m.recv_next);
        let accepted: Vec<u64> = m.pending.keys().copied().collect();
        let Some(p) = self.party.get_mut(owner as usize).and_then(|p| p.as_mut()) else {
            return Err(SeqError::NotMember);
        };
        if nv == 0 || nv != p.nv || keys.len() % nv as usize != 0 {
            return Err(SeqError::BadLength);
        }
        let mut took = 0;
        // B15: keys taken and late keys, for the late fill's carry
        let lf = self.late.is_some();
        let (mut lf_taken, mut lf_late) = (Vec::new(), Vec::new());
        for (off, k) in keys.chunks(nv as usize).enumerate() {
            let i = first_i + off as u64;
            if i < recv_next || accepted.contains(&i) || p.fixed.contains_key(&i) {
                self.stats.party_keys_late += 1;
                if lf {
                    lf_late.push((i, k.to_vec()));
                }
                continue;
            }
            if i >= composed + INPUT_WINDOW {
                self.stats.party_keys_refused += 1;
                continue;
            }
            if p.keys.contains_key(&i) {
                continue;
            }
            p.keys.insert(i, k.to_vec());
            self.stats.party_keys_rx += 1;
            took += 1;
            if lf {
                lf_taken.push((i, k.to_vec()));
            }
        }
        if lf {
            self.late_party_keys(owner, &lf_taken, &lf_late);
        }
        Ok(took)
    }

    /// V22: fix the keys of the owner inputs just accepted (missing = 0).
    fn fix_party_keys(&mut self, owner: u8, accepted: &[u64]) {
        let has_driven = self
            .members
            .iter()
            .flatten()
            .any(|m| m.driven.map_or(false, |d| d.0 == owner));
        let Some(p) = self.party.get_mut(owner as usize).and_then(|p| p.as_mut()) else {
            return;
        };
        for &i in accepted {
            let k = match p.keys.remove(&i) {
                Some(k) => k,
                None => {
                    if has_driven {
                        self.stats.party_keys_missing += 1;
                    }
                    vec![0; p.nv as usize]
                }
            };
            p.fixed.insert(i, k);
        }
    }

    /// V22: build the driven members' records due in set `n` from the
    /// parent's pending record of set `n` (V3-HOSTMIG: the lead's under a
    /// host statue, [`Sequencer::recipe_src`]) and the owner's fixed keys.
    fn fill_driven(&mut self, n: u64) {
        let host: Option<Vec<u8>> = self.recipe_src(n).map(|(_, r)| r);
        let Some(host) = host else {
            return;
        };
        for a in 1..8usize {
            let Some((owner, idx)) = self.members[a].as_ref().and_then(|m| m.driven) else {
                continue;
            };
            let (j, recv_next) = {
                let m = self.members[a].as_ref().unwrap();
                (m.j, m.recv_next)
            };
            if j > n {
                continue;
            }
            let i = n - j;
            if i < recv_next || self.members[a].as_ref().unwrap().pending.contains_key(&i) {
                continue;
            }
            let keys = match self.members.get(owner as usize).and_then(|m| m.as_ref()) {
                Some(o) if o.j <= n => {
                    let oi = n - o.j;
                    match self.party.get(owner as usize).and_then(|p| p.as_ref()).and_then(|p| p.fixed.get(&oi)) {
                        Some(k) => k.get(idx as usize).copied().unwrap_or(0),
                        // the owner's input came before its keys were taken
                        None if o.pending.contains_key(&oi) => {
                            self.stats.party_keys_missing += 1;
                            0
                        }
                        // the owner's input of this set is not there yet
                        None => continue,
                    }
                }
                _ => 0,
            };
            let m = self.members[a].as_mut().unwrap();
            m.pending.insert(i, party_record(&host, keys));
            m.recv_next = i + 1;
            self.stats.party_records += 1;
        }
    }

    pub fn is_statue(&self, aid: u8) -> bool {
        self.members
            .get(aid as usize)
            .and_then(|m| m.as_ref())
            .map_or(false, |m| m.statue.is_some())
    }

    /// Bitmap of statue members (K1).
    pub fn statues_bitmap(&self) -> u16 {
        let mut b = 0u16;
        for (a, m) in self.members.iter().enumerate() {
            if m.as_ref().map_or(false, |m| m.statue.is_some()) {
                b |= 1 << a;
            }
        }
        b
    }

    /// K1: build the statue records due in set `n` from the parent's
    /// pending record of set `n` (nothing when the parent's is not there).
    /// V3-HOSTMIG: under a host statue the source is the lead of set `n`
    /// and aid 0's own record is [`host_statue_record`].
    fn fill_statues(&mut self, n: u64) {
        let Some((lead, host)) = self.recipe_src(n) else {
            return;
        };
        let first = match self.host_flag2 {
            Some(_) => {
                if self.last_lead.map_or(false, |l| l != lead) {
                    self.stats.host_lead_changes += 1;
                }
                self.last_lead = Some(lead);
                0
            }
            None => 1,
        };
        let host_f2 = self.host_flag2;
        for a in first..8usize {
            let Some(m) = self.members[a].as_mut() else {
                continue;
            };
            let Some(left) = m.statue else {
                continue;
            };
            if m.j > n {
                continue;
            }
            let i = n - m.j;
            if i < m.recv_next || m.pending.contains_key(&i) {
                continue;
            }
            let released = left > 0;
            if released {
                m.statue = Some(left - 1);
                self.stats.statue_released += 1;
            }
            // REJOIN-1: from `from` on the returning station's keys (party recipe); none: its previous keys for at most
            // REJOIN_REPEAT_MAX records, then 0 (3.6 A-YERINE-GEC)
            if let Some(r) = self.rejoin.get_mut(&(a as u8)).filter(|r| n >= r.from) {
                // 3.7 M-DONUS (RJ-TOUCH): the set's touch; a set whose keys came without a touch is released, a set without
                // the station's input repeats its previous touch as long as it repeats the keys' window
                let t = r.touch.remove(&n);
                let k = match r.keys.remove(&n) {
                    Some(k) => {
                        r.last_key = k;
                        r.gap = 0;
                        r.last_touch = t;
                        k
                    }
                    None => {
                        r.missing += 1;
                        r.gap += 1;
                        if t.is_some() {
                            r.last_touch = t;
                        } else if r.gap > REJOIN_REPEAT_MAX {
                            r.last_touch = None;
                        }
                        if r.gap <= REJOIN_REPEAT_MAX && r.last_key != 0 {
                            r.repeated += 1;
                            r.last_key
                        } else {
                            0
                        }
                    }
                };
                let touch = r.last_touch.unwrap_or(REJOIN_TOUCH_NONE);
                r.records += 1;
                r.last_n = Some(n);
                if k != 0 {
                    r.records_keys += 1;
                    r.first_keys_n.get_or_insert(n);
                }
                r.keys.retain(|x, _| *x > n);
                r.touch.retain(|x, _| *x > n);
                // BOT-1: the mark until the parent's flag2 (its record of this set, or the host statue's frozen one)
                // names the seat; from that set on the seat's records are the plain drive
                let mut mark = false;
                if r.takeover && !r.done {
                    mark = true;
                    let f2 = host_f2.unwrap_or(if host.len() >= K1_RECORD_LEN { host[0x0B] } else { 0 });
                    if f2 & (1u8 << a) != 0 {
                        r.done = true;
                        r.tail = TAKEOVER_TAIL;
                        self.take_done.push((a as u8, r.owner));
                    }
                } else if r.takeover && r.tail > 0 {
                    mark = true;
                    r.tail -= 1;
                }
                let mut rec = match (a, self.host_flag2) {
                    (0, Some(f2)) => {
                        let mut x = host_statue_record(&host, true, f2);
                        let k = k & crate::proto::wire::PARTY_KEY_MASK;
                        x[0x08..0x0A].copy_from_slice(&k.to_le_bytes());
                        self.stats.host_statue_records += 1;
                        x
                    }
                    _ => party_record(&host, k),
                };
                if apply_rejoin_touch(&mut rec, touch) {
                    r.records_touch += 1;
                }
                if mark && rec.len() >= K1_RECORD_LEN {
                    rec[0x0B] = TAKEOVER_MARK;
                    self.stats.take_marked += 1;
                }
                m.pending.insert(i, rec);
                m.recv_next = i + 1;
                self.stats.statue_records += 1;
                continue;
            }
            match (a, self.host_flag2) {
                (0, Some(f2)) => {
                    m.pending.insert(i, host_statue_record(&host, released, f2));
                    self.stats.host_statue_records += 1;
                }
                _ => {
                    m.pending.insert(i, k1_statue_record(&host, released));
                }
            }
            m.recv_next = i + 1;
            self.stats.statue_records += 1;
        }
    }

    /// REJOIN-1: the statue seat `aid` takes the keys of the returning station's session `owner` from set `from` on (or
    /// from the first set whose statue record is not built yet, if later). A child must be a K1 statue; aid 0 must be
    /// the host statue (a room with host migration). The same owner asking again gets its first set back; another
    /// owner is refused while the seat is driven ([`Sequencer::rejoin_stop`] first). Returns the first set that takes
    /// the keys.
    pub fn rejoin_start(&mut self, aid: u8, owner: u64, from: u64) -> Result<u64, SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if let Some(r) = self.rejoin.get(&aid) {
            return if r.owner == owner { Ok(r.from) } else { Err(SeqError::AlreadyMember) };
        }
        if self.rejoin.values().any(|r| r.owner == owner) {
            return Err(SeqError::AlreadyMember);
        }
        if aid > MAX_AID || self.data_len != K1_RECORD_LEN || !self.is_statue(aid) || (aid == 0 && self.host_flag2.is_none()) {
            return Err(SeqError::StatueNotSupported);
        }
        let m = self.members[aid as usize].as_ref().unwrap();
        let first = from.max(m.j + m.recv_next);
        self.rejoin.insert(aid, Rejoin { aid, owner, from: first, ..Default::default() });
        Ok(first)
    }

    /// REJOIN-1: the returning station's keys for set `n`. Taken only from its owner, for a set from `from` on whose
    /// statue record is not built yet and within [`REJOIN_KEYS_AHEAD`] sets of the next one to build. Returns whether
    /// they were taken.
    pub fn rejoin_keys(&mut self, owner: u64, n: u64, keys: u16) -> bool {
        let Some(aid) = self.rejoin.values().find(|r| r.owner == owner).map(|r| r.aid) else { return false };
        let Some(m) = self.members[aid as usize].as_ref() else { return false };
        let next = m.j + m.recv_next;
        let r = self.rejoin.get_mut(&aid).unwrap();
        if n < r.from {
            return false;
        }
        if n < next {
            r.late += 1;
            return false;
        }
        if n >= next + REJOIN_KEYS_AHEAD {
            r.refused += 1;
            return false;
        }
        if r.keys.contains_key(&n) {
            return false;
        }
        r.keys.insert(n, keys & crate::proto::wire::PARTY_KEY_MASK);
        r.rx += 1;
        true
    }

    /// 3.7 M-DONUS (RJ-TOUCH): the returning station's touch for set `n` ([`REJOIN_TOUCH_NONE`] or `x | y << 8`), under
    /// the same rules as its keys ([`Sequencer::rejoin_keys`]: its owner, a set from `from` on whose record is not built yet,
    /// within [`REJOIN_KEYS_AHEAD`], first copy wins). Returns whether it was taken.
    pub fn rejoin_touch(&mut self, owner: u64, n: u64, touch: u16) -> bool {
        let Some(aid) = self.rejoin.values().find(|r| r.owner == owner).map(|r| r.aid) else { return false };
        let Some(m) = self.members[aid as usize].as_ref() else { return false };
        let next = m.j + m.recv_next;
        let r = self.rejoin.get_mut(&aid).unwrap();
        if n < r.from || n < next || n >= next + REJOIN_KEYS_AHEAD || r.touch.contains_key(&n) {
            return false;
        }
        r.touch.insert(n, if rejoin_touch_point(touch).is_some() { touch } else { REJOIN_TOUCH_NONE });
        r.touch_rx += 1;
        true
    }

    /// REJOIN-1: the returning station `owner` is gone again (its session dropped, it gave up, another one took the
    /// seat): its seat goes back to the statue recipe from the next record to build (the K1 start again: TP released
    /// for a few records, then neutral). Returns the drive's totals.
    pub fn rejoin_stop(&mut self, owner: u64) -> Option<Rejoin> {
        let aid = self.rejoin.values().find(|r| r.owner == owner)?.aid;
        let r = self.rejoin.remove(&aid)?;
        if let Some(m) = self.members[aid as usize].as_mut().filter(|m| m.statue.is_some()) {
            m.statue = Some(K1_RELEASE_RECORDS);
        }
        Some(r)
    }

    /// BOT-1 (`docs/v35/BOT-1.md`): the newcomer's session `owner` takes the lowest computer player's seat of `com_mask`
    /// (aids 1..7) that is not a member: the aid joins the running session (late join), becomes a K1 statue at once and
    /// is driven by `owner` from set `from` on (or from its first statue record, if later), its records marked
    /// ([`TAKEOVER_MARK`]) until the parent's flag2 names it. Refused under a host statue (no parent writes the seat
    /// into its connected set) and when `owner` already drives a seat. Returns the aid, the first set that takes the
    /// keys and the sets the statue unblocked.
    pub fn take_seat(&mut self, com_mask: u8, owner: u64, from: u64) -> Result<(u8, u64, Vec<ComposedSet>), SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if self.host_flag2.is_some() || self.data_len != K1_RECORD_LEN || self.members[0].is_none() {
            return Err(SeqError::StatueNotSupported);
        }
        if self.rejoin.values().any(|r| r.owner == owner) {
            return Err(SeqError::AlreadyMember);
        }
        let Some(aid) = (1..=MAX_AID.min(7))
            .find(|a| com_mask & (1u8 << a) != 0 && self.members[*a as usize].is_none() && self.aid_bitmap & (1u16 << a) != 0)
        else {
            return Err(SeqError::NotInBitmap);
        };
        self.join(aid)?;
        let sets = self.set_statue(aid)?;
        let m = self.members[aid as usize].as_ref().unwrap();
        let first = from.max(m.j + m.recv_next);
        self.rejoin.insert(aid, Rejoin { aid, owner, from: first, takeover: true, ..Default::default() });
        self.stats.take_seats += 1;
        Ok((aid, first, sets))
    }

    /// BOT-1: the takeovers that became done (the parent's flag2 names the seat) since the last call: (aid, owner).
    pub fn take_done(&mut self) -> Vec<(u8, u64)> {
        std::mem::take(&mut self.take_done)
    }

    /// REJOIN-1: the drive of seat `aid` (None = not driven).
    pub fn rejoin_of(&self, aid: u8) -> Option<&Rejoin> {
        self.rejoin.get(&aid)
    }

    /// REJOIN-1: the drive of the returning station `owner`.
    pub fn rejoin_by_owner(&self, owner: u64) -> Option<&Rejoin> {
        self.rejoin.values().find(|r| r.owner == owner)
    }

    /// REJOIN-1: every running drive (session end totals).
    pub fn rejoins(&self) -> impl Iterator<Item = &Rejoin> {
        self.rejoin.values()
    }

    /// The (aid, record) the statue / driven recipes copy for set `n`: aid
    /// 0's pending record of set `n` (the rule before V3-HOSTMIG, byte for
    /// byte), or under a host statue the record of the lead of set `n`
    /// ([`Sequencer::lead_of`]).
    fn recipe_src(&self, n: u64) -> Option<(u8, Vec<u8>)> {
        let src = if self.host_flag2.is_some() { self.lead_of(n)? } else { 0 };
        match self.members[src as usize].as_ref() {
            Some(p) if p.j <= n => p.pending.get(&(n - p.j)).cloned().map(|r| (src, r)),
            _ => None,
        }
    }

    /// V3-HOSTMIG F2: the lead of set `n`: the lowest-aid member that is
    /// neither a statue nor driven and is due in set `n` (J_s <= n).
    pub fn lead_of(&self, n: u64) -> Option<u8> {
        (0..8u8).find(|&a| {
            self.members[a as usize]
                .as_ref()
                .map_or(false, |m| m.statue.is_none() && m.driven.is_none() && m.j <= n)
        })
    }

    /// V3-HOSTMIG F2: the lead of the next set to compose (aid 0 while it
    /// is real).
    pub fn lead_aid(&self) -> Option<u8> {
        self.lead_of(self.next_n)
    }

    /// V3-HOSTMIG F2: Some(frozen flag2) while aid 0 is a host statue.
    pub fn host_statue_flag2(&self) -> Option<u8> {
        self.host_flag2
    }

    /// Members other than aid 0 and `except` that are neither statues nor
    /// driven (the live real children).
    fn live_count_except(&self, except: u8) -> usize {
        (1..8u8)
            .filter(|&a| a != except)
            .filter(|&a| self.members[a as usize].as_ref().map_or(false, |m| m.statue.is_none() && m.driven.is_none()))
            .count()
    }

    /// QC-PARTY (3.5): the owner aid of a V22 virtual station, or None.
    pub fn driven_owner(&self, aid: u8) -> Option<u8> {
        self.members.get(aid as usize)?.as_ref()?.driven.map(|d| d.0)
    }

    /// QC-PARTY (3.5): live *players* other than aid 0: the live real
    /// children ([`Self::live_count_except`]) plus the virtual stations driven
    /// by one of them (a Switch with 3 players is 3 players, not 1 device).
    /// A station driven by aid 0 or by no associated owner does not count (it
    /// stands still with its owner). Only the host-statue gate uses it; the
    /// lead and the K1 last-live rule stay on real members.
    fn live_players_except0(&self) -> usize {
        let real_live = |a: u8| a >= 1 && a < 8 && self.members[a as usize].as_ref().map_or(false, |m| m.statue.is_none() && m.driven.is_none());
        (1..8u8)
            .filter(|&a| match self.members[a as usize].as_ref() {
                Some(m) if m.statue.is_none() => match m.driven {
                    None => true,
                    Some((o, _)) => real_live(o),
                },
                _ => false,
            })
            .count()
    }

    /// V3-HOSTMIG F2: flag2 (+0x0B) of aid 0's newest real record: a
    /// received, not yet composed contiguous input, else its slot in the
    /// newest composed set that holds it (diagnostics: the frozen flag2 is
    /// the member set | 1, which the parent writes there).
    pub fn parent_last_flag2(&self) -> Option<u8> {
        let m = self.members[0].as_ref()?;
        if let Some((_, d)) = m.pending.range(..m.recv_next).next_back() {
            return d.get(0x0B).copied();
        }
        if self.data_len <= 0x0B {
            return None;
        }
        // aid 0 is the first record of every set that holds it
        self.ring.iter().rev().find(|set| set.recv_bitmap & 1 != 0).and_then(|set| set.data.get(0x0B).copied())
    }

    /// V3-HOSTMIG F2 (`docs/V3_HOST_ROUNDOK_PLAN.md` §3 F2, §11): aid 0 (the
    /// parent) is gone while the session runs: keep it as a host statue
    /// (module doc). Refused, with nothing changed, when the sequencer is
    /// halted, the records are not 32 bytes, aid 0 is not a member, or fewer
    /// than `min_live` (at least 1) live players remain (QC-PARTY: real
    /// children plus the virtual stations of a live real child) or no live
    /// real child is left to lead. Aid 0's
    /// driven stations become statues in the same step. Returns the sets
    /// this unblocks and the frozen flag2 (= the member set | 1); a second
    /// call returns no sets and the same flag2.
    pub fn set_host_statue(&mut self, min_live: usize) -> Result<(Vec<ComposedSet>, u8), SeqError> {
        if self.halted.is_some() {
            return Err(SeqError::Halted);
        }
        if self.data_len != K1_RECORD_LEN {
            return Err(SeqError::StatueNotSupported);
        }
        if self.members[0].is_none() {
            return Err(SeqError::NotMember);
        }
        if let Some(f2) = self.host_flag2 {
            return Ok((Vec::new(), f2));
        }
        // QC-PARTY: players, not devices; the lead needs one real live child
        if self.live_count_except(0) < 1 || self.live_players_except0() < min_live.max(1) {
            return Err(SeqError::StatueNotSupported);
        }
        let flag2 = (self.members_bitmap() as u8) | 1;
        {
            let m = self.members[0].as_mut().unwrap();
            let rn = m.recv_next;
            m.pending.retain(|i, _| *i < rn);
            m.statue = Some(K1_RELEASE_RECORDS);
            m.driven = None;
        }
        self.host_flag2 = Some(flag2);
        self.last_lead = None;
        self.stats.statues += 1;
        self.stats.host_statues += 1;
        // V22: the parent's own virtual stations go with it
        for a in 1..8usize {
            if let Some(d) = self.members[a].as_mut().filter(|d| d.driven.map_or(false, |x| x.0 == 0)) {
                d.driven = None;
                d.statue = Some(K1_RELEASE_RECORDS);
                self.stats.statues += 1;
            }
        }
        Ok((self.compose(), flag2))
    }

    /// Inputs `first_i ..` from `aid`. Returns newly composed sets.
    pub fn add_inputs(
        &mut self,
        aid: u8,
        first_i: u64,
        items: &[&[u8]],
    ) -> Result<Vec<ComposedSet>, SeqError> {
        if aid > MAX_AID {
            return Err(SeqError::NotMember);
        }
        if self.members[aid as usize].is_none() {
            return Err(SeqError::NotMember);
        }
        // K1: a statue's records come from the sequencer only
        if self.members[aid as usize].as_ref().map_or(false, |m| m.statue.is_some() || m.driven.is_some()) {
            return Err(SeqError::NotMember);
        }
        let dl = self.data_len;
        if items.iter().any(|x| x.len() != dl) {
            return Err(SeqError::BadLength);
        }
        let next_n = self.next_n;
        let mut viol: Vec<(u8, &'static str)> = Vec::new();
        let mut refused = false;
        let mut accepted: Vec<u64> = Vec::new();
        {
            let m = self.members[aid as usize].as_mut().unwrap();
            for (off, data) in items.iter().enumerate() {
                let i = first_i + off as u64;
                self.stats.inputs_rx += 1;
                // I1 causality: input i follows consumption of set K+i.
                if m.k + i >= next_n {
                    viol.push((1, "input for a set the station cannot have consumed"));
                    continue;
                }
                if i < m.composed {
                    // B15: the real input of a substitute is accepted as late
                    if let Some(l) = self.late.as_deref_mut() {
                        if l.take_late(aid, i, data, &mut m.recent) {
                            continue;
                        }
                    }
                    // already composed: must be an identical re-send
                    let h = hash64(data);
                    match m.recent.iter().find(|(x, _)| *x == i) {
                        Some((_, hh)) if *hh != h => {
                            viol.push((3, "re-sent input differs from composed input"))
                        }
                        _ => {}
                    }
                    self.stats.inputs_dup += 1;
                    continue;
                }
                if i >= m.composed + INPUT_WINDOW {
                    refused = true;
                    self.stats.inputs_refused += 1;
                    continue;
                }
                if let Some(prev) = m.pending.get(&i) {
                    if prev.as_slice() != *data {
                        viol.push((3, "re-sent input differs from pending input"));
                    }
                    self.stats.inputs_dup += 1;
                    continue;
                }
                if i != m.recv_next {
                    self.stats.inputs_buffered_ooo += 1;
                }
                m.pending.insert(i, data.to_vec());
                if let Some(l) = self.late.as_deref_mut() {
                    l.learn(aid, i, data);
                }
                accepted.push(i);
                while m.pending.contains_key(&m.recv_next) {
                    m.recv_next += 1;
                }
            }
        }
        for (w, what) in viol {
            self.violation(w, what);
        }
        if self.party[aid as usize].is_some() && !accepted.is_empty() {
            self.fix_party_keys(aid, &accepted);
        }
        let out = self.compose();
        if refused && out.is_empty() {
            return Err(SeqError::OutOfWindow);
        }
        Ok(out)
    }

    fn compose(&mut self) -> Vec<ComposedSet> {
        let mut out = Vec::new();
        loop {
            if self.halted.is_some() {
                break;
            }
            let n = self.next_n;
            if self.members.iter().flatten().any(|m| m.statue.is_some()) {
                self.fill_statues(n);
            }
            if self.members.iter().flatten().any(|m| m.driven.is_some()) {
                self.fill_driven(n);
            }
            let mut bitmap = 0u16;
            let mut ready = true;
            for (a, m) in self.members.iter().enumerate() {
                if let Some(m) = m {
                    if m.j <= n {
                        if !m.pending.contains_key(&(n - m.j)) {
                            ready = false;
                            break;
                        }
                        bitmap |= 1 << a;
                    }
                }
            }
            if !ready {
                break;
            }
            // U3I-7 round mode: an armed lowering decides here, once every
            // input due in its set is there
            if self.lower_at == Some(n) && self.try_lower(n) {
                continue;
            }
            // Only the L start sets may be empty: past them a set needs at
            // least one due member (otherwise nothing paces composition).
            if bitmap == 0 && n >= self.l as u64 {
                break;
            }
            // I2: bitmap equals the set of due members (structural check)
            let due: u16 = self
                .members
                .iter()
                .enumerate()
                .filter(|(_, m)| m.as_ref().map_or(false, |m| m.j <= n))
                .fold(0, |b, (a, _)| b | (1 << a));
            if due != bitmap {
                self.violation(2, "partial set");
                break;
            }
            let mut data = Vec::with_capacity(bitmap.count_ones() as usize * self.data_len);
            let mut i3 = false;
            for a in 0..8usize {
                if bitmap & (1 << a) == 0 {
                    continue;
                }
                let m = self.members[a].as_mut().unwrap();
                let i = n - m.j;
                if m.composed != i {
                    i3 = true;
                }
                let d = m.pending.remove(&i).expect("checked");
                m.recent.push_back((i, hash64(&d)));
                if m.recent.len() > RESEND_WINDOW as usize {
                    m.recent.pop_front();
                }
                m.composed = i + 1;
                // B15: the carry of hidden presses (the I3 hash above stays the received bytes')
                let real = m.statue.is_none();
                let d = match self.late.as_deref_mut() {
                    Some(l) => l.compose_record(a as u8, i, d, real),
                    None => d,
                };
                data.extend_from_slice(&d);
            }
            if i3 {
                self.violation(3, "input composed out of order");
                break;
            }
            let hash = set_hash(n, bitmap, &data);
            let set = ComposedSet {
                n,
                recv_bitmap: bitmap,
                data,
                hash,
            };
            self.ring.push_back(set.clone());
            if self.ring.len() > RESEND_WINDOW as usize {
                self.ring.pop_front();
            }
            self.next_n += 1;
            self.stats.sets_composed += 1;
            // V22: an owner's fixed keys are needed until its input is composed
            for o in 0..8usize {
                if let (Some(p), Some(m)) = (self.party[o].as_mut(), self.members[o].as_ref()) {
                    let c = m.composed;
                    p.fixed.retain(|i, _| *i >= c);
                    p.keys.retain(|i, _| *i >= c);
                }
            }
            out.push(set);
        }
        out
    }
}

/// L from an RTT quantile (PLAN §3.6 approximation: ceil((RTT_q + 8 ms)/F),
/// clamped to [L_MIN, L_MAX] = [2, 9]).
pub fn l_from_rtt_quantile_uncapped(rtt_q_ms: f64) -> u32 {
    let f = 1000.0 / crate::DS_FRAME_HZ;
    ((rtt_q_ms + 8.0) / f).ceil().max(L_MIN as f64) as u32
}

/// [`l_from_rtt_quantile_uncapped`] clamped to [L_MIN, L_MAX].
pub fn l_from_rtt_quantile(rtt_q_ms: f64) -> u32 {
    l_from_rtt_quantile_uncapped(rtt_q_ms).clamp(L_MIN, L_MAX)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn input(aid: u8, i: u64) -> Vec<u8> {
        let mut v = vec![0u8; 32];
        v[0] = aid;
        v[1..9].copy_from_slice(&i.to_le_bytes());
        v
    }

    #[test]
    fn open_compose_and_lag() {
        let (mut s, start) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        assert_eq!(start.len(), 3);
        assert!(start.iter().all(|x| x.recv_bitmap == 0));
        // each station consumes set k+i then sends input i
        for i in 0..10u64 {
            let mut got = Vec::new();
            for a in 0..3u8 {
                let d = input(a, i);
                got.extend(s.add_inputs(a, i, &[&d]).unwrap());
            }
            assert_eq!(got.len(), 1);
            let set = &got[0];
            assert_eq!(set.n, i + 3);
            assert_eq!(set.recv_bitmap, 0x07);
            for a in 0..3usize {
                assert_eq!(set.data[a * 32], a as u8);
                assert_eq!(u64::from_le_bytes(set.data[a * 32 + 1..a * 32 + 9].try_into().unwrap()), i);
            }
        }
    }

    #[test]
    fn late_join_gets_lag_l() {
        let (mut s, _) = Sequencer::open(2, 0x03, 32, &[0], true);
        // parent alone runs a bit
        for i in 0..5u64 {
            s.add_inputs(0, i, &[&input(0, i)]).unwrap();
        }
        assert_eq!(s.newest(), Some(6));
        let (k, j) = s.join(1).unwrap();
        assert_eq!((k, j), (7, 9));
        // parent continues: sets 7, 8 composed without aid 1 (not due)
        let out = s.add_inputs(0, 5, &[&input(0, 5), &input(0, 6)]).unwrap();
        assert_eq!(out.len(), 2);
        assert!(out.iter().all(|x| x.recv_bitmap == 0x01));
        // set 9 needs aid 1's input 0
        let out = s.add_inputs(0, 7, &[&input(0, 7)]).unwrap();
        assert!(out.is_empty());
        let out = s.add_inputs(1, 0, &[&input(1, 0)]).unwrap();
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].n, 9);
        assert_eq!(out[0].recv_bitmap, 0x03);
    }

    #[test]
    fn halt_on_member_loss() {
        let (mut s, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        s.leave(1);
        let out = s.add_inputs(0, 0, &[&input(0, 0)]).unwrap();
        assert!(out.is_empty());
        assert!(s.is_halted());
    }

    #[test]
    fn dup_and_causality_checks() {
        let (mut s, _) = Sequencer::open(2, 0x03, 32, &[0, 1], false);
        s.add_inputs(0, 0, &[&input(0, 0)]).unwrap();
        // identical dup is fine
        s.add_inputs(0, 0, &[&input(0, 0)]).unwrap();
        assert_eq!(s.asserts.total(), 0);
        // different bytes for the same index: I3
        s.add_inputs(0, 0, &[&input(9, 9)]).unwrap();
        assert_eq!(s.asserts.i3, 1);
        // causality: input 5 when only sets 0,1 exist -> I1
        let (mut s2, _) = Sequencer::open(2, 0x03, 32, &[0, 1], false);
        s2.add_inputs(1, 5, &[&input(1, 5)]).ok();
        assert_eq!(s2.asserts.i1, 1);
    }

    /// A host-like 32-byte record: RNG word `seed`, flag bits from `flag`,
    /// a message when bit1 is set, keys and touch set (to see them dropped).
    fn host_rec(i: u64, flag: u8) -> Vec<u8> {
        let mut v = vec![0u8; 32];
        v[0..8].copy_from_slice(&[0x10, 0, 0x20, 0, 1, 0, 0, 0]);
        v[8] = 0x41; // keys
        v[0x0A] = flag;
        v[0x0B] = 0x07; // flag2 (host only)
        v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
        for k in 0..16 {
            v[0x10 + k] = 0xA0 + k as u8;
        }
        v
    }

    #[test]
    fn k1_statue_record_recipe() {
        let h = host_rec(5, 0x0F);
        let r = k1_statue_record(&h, true);
        assert_eq!(&r[0..8], &K1_TP_RELEASED);
        assert_eq!(r[8], 0);
        assert_eq!(r[9], 0);
        assert_eq!(r[0x0A], 0x08 | 0x06 | 0x01);
        assert_eq!(r[0x0B], 0);
        assert_eq!(&r[0x0C..0x10], &h[0x0C..0x10]);
        assert_eq!(&r[0x10..0x20], &h[0x10..0x20]);
        let n = k1_statue_record(&host_rec(6, 0x09), false);
        assert_eq!(&n[0..10], &[0u8; 10]);
        assert_eq!(n[0x0A], 0x08);
        assert_eq!(&n[0x10..0x20], &[0u8; 16]);
        assert_eq!(&n[0x0C..0x10], &host_rec(6, 0x09)[0x0C..0x10]);
    }

    #[test]
    fn k1_statue_keeps_member_set_and_mirrors_parent() {
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        // three stations play inputs 0..4
        for i in 0..5u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            s.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        assert_eq!(s.newest(), Some(6));
        // aid 2 sent input 5 and then went silent; the others go on
        s.add_inputs(2, 5, &[&input(2, 5)]).unwrap();
        let mut got = Vec::new();
        for i in 5..8u64 {
            got.extend(s.add_inputs(0, i, &[&host_rec(i, if i == 6 { 0x0F } else { 0x09 })]).unwrap());
            got.extend(s.add_inputs(1, i, &[&input(1, i)]).unwrap());
        }
        // set 7 (input 5) is complete, 8 and 9 wait for aid 2
        assert_eq!(got.len(), 1);
        assert_eq!(got[0].n, 7);
        let out = s.set_statue(2).unwrap();
        assert!(s.is_statue(2));
        assert_eq!(s.statues_bitmap(), 0x04);
        assert_eq!(out.iter().map(|x| x.n).collect::<Vec<_>>(), vec![8, 9]);
        for set in &out {
            assert_eq!(set.recv_bitmap, 0x07, "member set unchanged");
            let host = &set.data[0..32];
            let st = &set.data[64..96];
            assert_eq!(&st[0x0C..0x10], &host[0x0C..0x10], "RNG word mirrored");
            assert_eq!(st[8], 0);
            assert_eq!(st[0x0A] & 0x06, host[0x0A] & 0x06);
            assert_eq!(&st[0..8], &K1_TP_RELEASED);
        }
        // the message of input 6 (host bit1, set 8) is mirrored; none in set 9
        assert_eq!(&out[0].data[64 + 0x10..96], &out[0].data[0x10..0x20]);
        assert_eq!(&out[1].data[64 + 0x10..96], &[0u8; 16]);
        // the statue's real input can no longer arrive
        assert_eq!(s.add_inputs(2, 8, &[&input(2, 8)]), Err(SeqError::NotMember));
        // the release records run out, then the neutral recipe
        let mut neutral = 0;
        for i in 8..40u64 {
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            for set in s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap() {
                let st = &set.data[64..96];
                assert_eq!(set.recv_bitmap, 0x07);
                if st[0x0A] & 1 == 0 {
                    neutral += 1;
                    assert_eq!(&st[0..10], &[0u8; 10]);
                }
            }
        }
        assert_eq!(s.stats.statue_released, K1_RELEASE_RECORDS as u64);
        assert!(neutral > 20);
        assert_eq!(s.asserts.total(), 0);
        assert!(!s.is_halted());
        // the parent's loss still halts
        s.leave(0);
        assert!(s.is_halted());
    }

    /// BOT-1: a newcomer takes the lowest free computer seat of its mask: the aid joins, is a statue at once, its records
    /// carry the keys from `from` on and TAKEOVER_MARK at +0x0B until the parent's flag2 names the seat; then plain
    /// party records, `take_done` once. A second newcomer gets the next seat; refusals: no free seat, same owner, host
    /// statue.
    #[test]
    fn take_seat_marks_until_the_parent_names_the_seat() {
        let hr = |i: u64, f2: u8| {
            let mut v = host_rec(i, 0x09);
            v[0x0B] = f2;
            v
        };
        let (mut s, _) = Sequencer::open(2, 0xFF, 32, &[0, 1], true);
        for i in 0..4u64 {
            s.add_inputs(0, i, &[&hr(i, 0x03)]).unwrap();
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
        }
        assert_eq!(s.take_seat(0x02, 9, 0).map(|x| x.0), Err(SeqError::NotInBitmap), "aid 1 is a member, no other seat");
        let (aid, from, _) = s.take_seat(0xFC, 77, 0).unwrap();
        assert_eq!(aid, 2);
        assert_eq!(s.take_seat(0xFC, 77, 0).map(|x| x.0), Err(SeqError::AlreadyMember), "one seat per owner");
        let (aid2, _, _) = s.take_seat(0xFC, 78, 0).unwrap();
        assert_eq!(aid2, 3, "the second newcomer gets the next seat");
        assert_eq!(s.members_bitmap(), 0x0F);
        assert!(s.is_statue(2) && s.is_statue(3));
        let mut sets = Vec::new();
        for i in 4..40u64 {
            assert!(s.rejoin_keys(77, i + 8, 0x0001) || i + 8 < from);
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            // the parent names aid 2 in its connected set from its input 20 on (set 22), aid 3 never
            sets.extend(s.add_inputs(0, i, &[&hr(i, if i >= 20 { 0x07 } else { 0x03 })]).unwrap());
        }
        let mut marked = 0;
        for set in &sets {
            if set.n < from {
                continue;
            }
            assert_eq!(set.recv_bitmap, 0x0F, "set {}", set.n);
            let host = &set.data[0..32];
            let r2 = &set.data[64..96];
            let r3 = &set.data[96..128];
            assert_eq!(r3[0x0B], TAKEOVER_MARK, "aid 3 stays marked (set {})", set.n);
            let mut want = party_record(host, if set.n >= 12 { 1 } else { 0 });
            if host[0x0B] & 0x04 != 0 && set.n >= 22 + TAKEOVER_TAIL as u64 + 1 {
                assert_eq!(r2, want.as_slice(), "plain drive once named and the tail is over (set {})", set.n);
            } else {
                want[0x0B] = TAKEOVER_MARK;
                assert_eq!(r2, want.as_slice(), "marked until named, then the tail (set {})", set.n);
                marked += 1;
            }
        }
        assert!(marked > 0);
        assert_eq!(s.take_done(), vec![(2, 77)]);
        assert!(s.take_done().is_empty(), "once");
        assert!(s.rejoin_of(2).unwrap().done && !s.rejoin_of(3).unwrap().done);
        // the second newcomer leaves before its seat was named: a plain statue again, no mark
        s.rejoin_stop(78).unwrap();
        let mut more = Vec::new();
        for i in 40..50u64 {
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            more.extend(s.add_inputs(0, i, &[&hr(i, 0x07)]).unwrap());
        }
        assert!(more.iter().filter(|x| x.n >= 44).all(|x| x.data[96 + 0x0B] == 0), "no mark after the stop");
        // under a host statue nothing is handed over
        let (mut h, _) = Sequencer::open(2, 0xFF, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            h.add_inputs(0, i, &[&hr(i, 0x07)]).unwrap();
            h.add_inputs(1, i, &[&input(1, i)]).unwrap();
            h.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        h.set_host_statue(1).unwrap();
        assert_eq!(h.take_seat(0xF8, 5, 0).map(|x| x.0), Err(SeqError::StatueNotSupported));
    }

    #[test]
    fn rejoin_drives_a_statue_from_its_set_and_never_waits() {
        // REJOIN-1: three stations, aid 2 a statue; the returning station's session 77 drives it
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            s.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        s.set_statue(2).unwrap();
        assert_eq!(s.rejoin_start(1, 77, 0), Err(SeqError::StatueNotSupported), "a live child cannot be driven");
        assert_eq!(s.rejoin_start(0, 77, 0), Err(SeqError::StatueNotSupported), "nor the parent without a host statue");
        // asked for set 3 (already built): the first set whose statue record is not built yet
        let from = s.rejoin_start(2, 77, 3).unwrap();
        assert_eq!(from, 6);
        assert_eq!(s.rejoin_start(2, 77, 9), Ok(6), "the same owner gets its set back");
        assert_eq!(s.rejoin_start(2, 78, 9), Err(SeqError::AlreadyMember), "another owner cannot take a driven seat");
        assert!(!s.rejoin_keys(78, 8, 0x01), "another session's keys are ignored");
        assert!(!s.rejoin_keys(77, 5, 0x01), "before `from`");
        assert!(s.rejoin_keys(77, 8, 0x0010 | 0x8000), "taken (masked)");
        assert!(!s.rejoin_keys(77, 8, 0x0020), "first copy wins");
        assert!(s.rejoin_keys(77, 10, 0x0001));
        assert!(!s.rejoin_keys(77, 6 + REJOIN_KEYS_AHEAD, 1), "beyond the window");
        let mut sets = Vec::new();
        for i in 4..12u64 {
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        // set 9's record is built: keys for it are late now
        assert!(!s.rejoin_keys(77, 9, 0x0040));
        for set in &sets {
            assert_eq!(set.recv_bitmap, 0x07, "member set unchanged");
            let host = &set.data[0..32];
            let st = &set.data[64..96];
            // 3.6 A-YERINE-GEC: a set without keys repeats the previous keys (9 = 8's, 11.. = 10's); none before the first
            let want = match set.n {
                8 | 9 => party_record(host, 0x0010),
                n if n >= 10 => party_record(host, 0x0001),
                n if n >= from => party_record(host, 0),
                _ => continue,
            };
            assert_eq!(st, want.as_slice(), "set {}", set.n);
        }
        let r = s.rejoin_of(2).unwrap();
        assert_eq!((r.aid, r.owner, r.from, r.rx, r.first_keys_n), (2, 77, 6, 2, Some(8)));
        assert_eq!((r.late, r.refused), (1, 1));
        assert_eq!(r.missing, r.records - r.rx, "every record without its own keys is missing");
        assert_eq!(r.repeated, r.missing - 2, "sets 6 and 7 had no previous keys to repeat");
        assert_eq!(r.records_keys, r.records - 2);
        assert!(s.is_statue(2), "still a statue for the room (K1 bookkeeping unchanged)");
        // the returning station drops again: the statue recipe from the next record (released again, then neutral)
        let tot = s.rejoin_stop(77).unwrap();
        assert_eq!((tot.aid, tot.records), (2, 8));
        assert!(s.rejoin_of(2).is_none() && s.rejoin_stop(77).is_none());
        assert!(!s.rejoin_keys(77, 14, 0x01), "a stopped drive takes no keys");
        let mut more = Vec::new();
        for i in 12..30u64 {
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            more.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        let rel = more.iter().filter(|x| x.n >= 14).take(K1_RELEASE_RECORDS as usize).all(|x| x.data[64 + 0x0A] & 1 != 0);
        assert!(rel, "released records again after the stop");
        for set in more.iter().filter(|x| x.n >= 14) {
            assert_eq!(&set.data[64 + 8..64 + 10], &[0, 0], "no keys after the stop (set {})", set.n);
        }
        // and a second return takes the seat again from its own first unbuilt set
        let from2 = s.rejoin_start(2, 79, 0).unwrap();
        assert_eq!(from2, 32);
        assert_eq!(s.asserts.total(), 0);
    }

    /// 3.6 A-YERINE-GEC (H-108): a driven seat's set without the station's keys repeats its previous keys for at most
    /// REJOIN_REPEAT_MAX records, then 0; a real key (0 included) ends the repeat at once; counted in `missing` / `repeated`.
    #[test]
    fn rejoin_repeats_the_previous_keys_for_a_while() {
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            s.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        s.set_statue(2).unwrap();
        let from = s.rejoin_start(2, 77, 0).unwrap();
        let gap_end = from + 1 + REJOIN_REPEAT_MAX;   // sets from+1 ..= from+REJOIN_REPEAT_MAX repeat, then 0
        let back = gap_end + 5;
        let mut sets = Vec::new();
        for i in 4..(back + 8) {
            // keys: Right at `from`, nothing until `back`, then 0 (released) at `back`, Left at `back + 1`, nothing after
            for (n, k) in [(from, 0x0010u16), (back, 0), (back + 1, 0x0020)] {
                if n >= i && n < i + 4 {
                    s.rejoin_keys(77, n, k);
                }
            }
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        let mut seen = 0;
        for set in sets.iter().filter(|x| x.n >= from && x.n < back + 4) {
            let host = &set.data[0..32];
            let k = match set.n {
                n if n <= from + REJOIN_REPEAT_MAX => 0x0010,
                n if n < back => 0,
                n if n == back => 0,
                n if n <= back + 1 + REJOIN_REPEAT_MAX => 0x0020,
                _ => 0,
            };
            assert_eq!(&set.data[64..96], party_record(host, k).as_slice(), "set {}", set.n);
            seen += 1;
        }
        assert!(seen as u64 >= back + 4 - from - 1);
        let r = s.rejoin_of(2).unwrap();
        assert_eq!(r.rx, 3);
        assert_eq!(r.missing, r.records - 3);
        assert_eq!(r.repeated, REJOIN_REPEAT_MAX + (r.last_n.unwrap() - (back + 1)).min(REJOIN_REPEAT_MAX));
        let j = serde_json::to_string(r).unwrap();
        assert!(j.contains(&format!(r#""missing":{},"repeated":{}"#, r.missing, r.repeated)), "{}", j);
        assert_eq!(s.asserts.total(), 0);
    }

    /// 3.7 M-DONUS (RJ-TOUCH, H-102): the returning station's touch reaches its seat's record: the TP block of a touching
    /// station (x, y, touch 1, validity 0, flag bit 0); a set whose keys came without a touch is released; a set without the
    /// station's input repeats the previous touch within the keys' repeat window, then releases; first copy wins; a
    /// malformed point (y >= 192) reads as released; the totals count it (absent from the JSON while 0).
    #[test]
    fn rejoin_touch_reaches_the_seat_record() {
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            s.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        s.set_statue(2).unwrap();
        assert!(!s.rejoin_touch(77, 8, 0x3040), "no drive yet");
        let from = s.rejoin_start(2, 77, 0).unwrap();
        let p = |x: u16, y: u16| x | (y << 8);
        // from: keys + touch (64, 48); from+1: keys, no touch (released); from+2: keys + touch (200, 150), then nothing for a
        // while (repeat, then released); gap_end+2: keys + a malformed touch (y 200: released)
        let gap_end = from + 2 + REJOIN_REPEAT_MAX;
        let bad = gap_end + 2;
        assert!(s.rejoin_keys(77, from, 0x0010) && s.rejoin_touch(77, from, p(64, 48)));
        assert!(!s.rejoin_touch(77, from, p(1, 1)), "first copy wins");
        assert!(!s.rejoin_touch(78, from + 1, p(1, 1)), "another session's touch is ignored");
        assert!(s.rejoin_keys(77, from + 1, 0x0010));
        assert!(s.rejoin_keys(77, from + 2, 0) && s.rejoin_touch(77, from + 2, p(200, 150)));
        let mut sets = Vec::new();
        for i in 4..(bad + 6) {
            if bad >= i && bad < i + 4 && !s.rejoin_of(2).unwrap().touch.contains_key(&bad) {
                s.rejoin_keys(77, bad, 0);
                s.rejoin_touch(77, bad, p(10, 200));
            }
            s.add_inputs(1, i, &[&input(1, i)]).unwrap();
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        let mut touching = 0;
        for set in sets.iter().filter(|x| x.n >= from && x.n <= bad + 1) {
            let host = &set.data[0..32];
            let k = match set.n {
                n if n <= from + 1 => 0x0010,
                _ => 0,
            };
            let mut want = party_record(host, k);
            let pt = match set.n {
                n if n == from => Some((64u16, 48u16)),
                n if n >= from + 2 && n <= gap_end => Some((200, 150)),
                _ => None,
            };
            if let Some((x, y)) = pt {
                want[0..8].copy_from_slice(&[x as u8, (x >> 8) as u8, y as u8, (y >> 8) as u8, 1, 0, 0, 0]);
                touching += 1;
            }
            assert_eq!(&set.data[64..96], want.as_slice(), "set {}", set.n);
            assert_eq!(set.data[64 + 0x0A] & 1, 1, "flag bit 0 (TP written) on every driven record");
        }
        assert_eq!(touching, 2 + REJOIN_REPEAT_MAX);
        let r = s.rejoin_of(2).unwrap();
        assert_eq!((r.touch_rx, r.records_touch), (3, 2 + REJOIN_REPEAT_MAX));
        let j = serde_json::to_string(r).unwrap();
        assert!(j.contains(&format!(r#""touch_rx":3,"records_touch":{}"#, 2 + REJOIN_REPEAT_MAX)), "{}", j);
        // a drive without any touch keeps the 3.6 summary byte for byte (no touch fields)
        let (mut q, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            q.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            q.add_inputs(1, i, &[&input(1, i)]).unwrap();
            q.add_inputs(2, i, &[&input(2, i)]).unwrap();
        }
        q.set_statue(2).unwrap();
        q.rejoin_start(2, 9, 0).unwrap();
        assert!(!serde_json::to_string(q.rejoin_of(2).unwrap()).unwrap().contains("touch"));
        assert_eq!(s.asserts.total(), 0);
    }

    #[test]
    fn rejoin_drives_the_host_statue_with_its_keys() {
        // REJOIN-1, host return: aid 0 a host statue; the returning host's keys go into aid 0's host-statue record
        let mut s = hs_seq3();
        for i in 5..8u64 {
            s.add_inputs(1, i, &[&kid_rec(1, i, 0x09)]).unwrap();
            s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap();
        }
        let (_, flag2) = s.set_host_statue(2).unwrap();
        let from = s.rejoin_start(0, 55, 0).unwrap();
        assert!(s.rejoin_keys(55, from + 1, 0x0001));
        let mut all = Vec::new();
        for i in 8..30u64 {
            s.add_inputs(1, i, &[&kid_rec(1, i, 0x09)]).unwrap();
            all.extend(s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap());
        }
        let mut seen = 0;
        for set in all.iter().filter(|x| x.n >= from) {
            let lead = &set.data[32..64];
            let mut want = host_statue_record(lead, true, flag2);
            // 3.6 A-YERINE-GEC: its keys, then repeated for REJOIN_REPEAT_MAX records without keys
            if set.n >= from + 1 && set.n <= from + 1 + REJOIN_REPEAT_MAX {
                want[0x08] = 0x01;
                seen += 1;
            }
            assert_eq!(&set.data[0..32], want.as_slice(), "set {}", set.n);
            assert_eq!(set.recv_bitmap, 0x07);
        }
        assert_eq!(seen, 1 + REJOIN_REPEAT_MAX);
        assert!(s.is_statue(0) && s.host_statue_flag2() == Some(flag2), "still the host statue for the room");
        assert_eq!(s.lead_aid(), Some(1), "the lead stays the live child");
        assert_eq!(s.rejoin_of(0).map(|r| (r.records_keys, r.repeated)), Some((1 + REJOIN_REPEAT_MAX, REJOIN_REPEAT_MAX)));
        assert_eq!(s.asserts.total(), 0);
    }

    #[test]
    fn k1_statue_drops_inputs_past_a_gap_and_refuses_parent() {
        let (mut s, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        assert_eq!(s.set_statue(0), Err(SeqError::StatueNotSupported));
        s.add_inputs(0, 0, &[&host_rec(0, 0x09)]).unwrap();
        s.add_inputs(1, 0, &[&input(1, 0)]).unwrap();
        // aid 1 sent input 2 but never 1
        s.add_inputs(1, 2, &[&input(1, 2)]).ok();
        s.set_statue(1).unwrap();
        let mut sets = Vec::new();
        for i in 1..4u64 {
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        assert_eq!(sets.len(), 3);
        for set in &sets {
            assert_eq!(&set.data[32 + 0x0C..32 + 0x10], &set.data[0x0C..0x10]);
        }
        let (mut s2, _) = Sequencer::open(2, 0x03, 16, &[0, 1], true);
        assert_eq!(s2.set_statue(1), Err(SeqError::StatueNotSupported));
    }

    // ------------------------------------------------ V3-HOSTMIG F2 host statue

    /// A child's record: the parent's RNG word and message of input i (as
    /// every live station has them), its own keys and (aid, i) in the TP
    /// block so it is told apart from a recipe record.
    fn kid_rec(aid: u8, i: u64, flag: u8) -> Vec<u8> {
        let mut v = host_rec(i, flag);
        v[0] = aid;
        v[1] = i as u8;
        v[8] = 0x50 + aid;
        v[0x0B] = 0;
        v
    }

    #[test]
    fn host_statue_record_is_the_k1_recipe_with_flag2() {
        for flag in [0x09u8, 0x0B, 0x0D, 0x0F] {
            let src = kid_rec(1, 7, flag);
            for released in [true, false] {
                let mut want = k1_statue_record(&src, released);
                want[0x0B] = 0x0F;
                assert_eq!(host_statue_record(&src, released, 0x0F), want);
            }
        }
        // a short source gives the zero record, like k1_statue_record
        assert_eq!(host_statue_record(&[1, 2, 3], true, 7), vec![0u8; 32]);
    }

    /// Three stations play inputs 0..4; the parent's input 5 arrives, then
    /// it is gone.
    fn hs_seq3() -> Sequencer {
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..5u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(1, i, &[&kid_rec(1, i, 0x09)]).unwrap();
            s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap();
        }
        s.add_inputs(0, 5, &[&host_rec(5, 0x09)]).unwrap();
        s
    }

    #[test]
    fn host_statue_mirrors_the_lead_and_freezes_flag2() {
        let mut s = hs_seq3();
        assert_eq!(s.lead_aid(), Some(0), "aid 0 leads while it is real");
        // the children go on alone: set 7 (input 5) completes, 8 waits
        let mut got = Vec::new();
        for i in 5..8u64 {
            let fl = if i == 6 { 0x0F } else { 0x09 };
            got.extend(s.add_inputs(1, i, &[&kid_rec(1, i, fl)]).unwrap());
            got.extend(s.add_inputs(2, i, &[&kid_rec(2, i, fl)]).unwrap());
            if i == 5 {
                // the parent's input 7 arrives past a gap (6 never does)
                s.add_inputs(0, 7, &[&host_rec(7, 0x09)]).unwrap();
            }
        }
        assert_eq!(got.iter().map(|x| x.n).collect::<Vec<_>>(), vec![7]);
        let (out, flag2) = s.set_host_statue(2).unwrap();
        assert_eq!(flag2, 0x07, "member set | 1");
        assert_eq!(s.host_statue_flag2(), Some(0x07));
        assert_eq!(s.parent_last_flag2(), Some(0x07));
        assert!(s.is_statue(0));
        assert_eq!(s.lead_aid(), Some(1));
        // sets 8 and 9 (inputs 6, 7): aid 0's input 7 came past the gap and
        // is dropped; both carry the recipe of aid 1's record
        assert_eq!(out.iter().map(|x| x.n).collect::<Vec<_>>(), vec![8, 9]);
        for set in &out {
            assert_eq!(set.recv_bitmap, 0x07);
            let lead = &set.data[32..64];
            let a0 = &set.data[0..32];
            assert_eq!(a0, host_statue_record(lead, true, 0x07).as_slice(), "set {}", set.n);
            assert_eq!(&a0[0x0C..0x10], &lead[0x0C..0x10], "RNG word from the lead");
        }
        // the lead's message (bit1, input 6 = set 8) is mirrored; none in 9
        assert_eq!(&out[0].data[0x10..0x20], &out[0].data[32 + 0x10..64]);
        assert_eq!(out[0].data[0x0A], 0x08 | 0x06 | 0x01);
        assert_eq!(&out[1].data[0x10..0x20], &[0u8; 16]);
        // no real input from aid 0 any more
        assert_eq!(s.add_inputs(0, 8, &[&host_rec(8, 0x09)]), Err(SeqError::NotMember));
        // 8 released records, then neutral, flag2 always frozen
        let mut all = out.clone();
        for i in 8..40u64 {
            s.add_inputs(1, i, &[&kid_rec(1, i, 0x09)]).unwrap();
            all.extend(s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap());
        }
        let rel = all.iter().filter(|x| x.data[0x0A] & 1 != 0).count();
        assert_eq!(rel, K1_RELEASE_RECORDS as usize);
        for set in &all {
            let lead = &set.data[32..64];
            let released = set.data[0x0A] & 1 != 0;
            assert_eq!(&set.data[0..32], host_statue_record(lead, released, 0x07).as_slice());
        }
        assert_eq!(s.stats.host_statues, 1);
        assert_eq!(s.stats.host_statue_records, all.len() as u64);
        assert_eq!(s.stats.host_lead_changes, 0);
        assert_eq!(s.asserts.total(), 0);
        // a second call changes nothing
        assert_eq!(s.set_host_statue(2), Ok((Vec::new(), 0x07)));
        assert_eq!(s.stats.host_statues, 1);
    }

    #[test]
    fn host_statue_lead_moves_down_the_live_aids() {
        let (mut s, _) = Sequencer::open(2, 0x0F, 32, &[0, 1, 2, 3], true);
        for i in 0..3u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            for a in 1..4u8 {
                s.add_inputs(a, i, &[&kid_rec(a, i, 0x09)]).unwrap();
            }
        }
        let (_, f2) = s.set_host_statue(2).unwrap();
        assert_eq!(f2, 0x0F);
        let mut sets = Vec::new();
        let play = |s: &mut Sequencer, live: &[u8], from: u64, to: u64, sets: &mut Vec<ComposedSet>| {
            for i in from..to {
                for &a in live {
                    sets.extend(s.add_inputs(a, i, &[&kid_rec(a, i, 0x09)]).unwrap());
                }
            }
        };
        play(&mut s, &[1, 2, 3], 3, 10, &mut sets);
        // the lead (aid 1) becomes a K1 statue: aid 2 leads from its first
        // missing input on, for aid 0 and for aid 1 alike
        s.set_statue(1).unwrap();
        assert_eq!(s.lead_aid(), Some(2));
        play(&mut s, &[2, 3], 10, 20, &mut sets);
        s.set_statue(2).unwrap();
        assert_eq!(s.lead_aid(), Some(3));
        play(&mut s, &[3], 20, 30, &mut sets);
        // the last live member cannot become a statue
        assert_eq!(s.set_statue(3), Err(SeqError::StatueNotSupported));
        assert!(!s.is_statue(3));
        assert_eq!(s.stats.host_lead_changes, 2);
        for set in &sets {
            assert_eq!(set.recv_bitmap, 0x0F);
            let lead = (1..4usize).find(|&a| set.data[a * 32 + 8] == 0x50 + a as u8).expect("a live record");
            let src = &set.data[lead * 32..lead * 32 + 32];
            for a in 0..lead {
                let r = &set.data[a * 32..a * 32 + 32];
                let released = r[0x0A] & 1 != 0;
                let want = if a == 0 { host_statue_record(src, released, 0x0F) } else { k1_statue_record(src, released) };
                assert_eq!(r, want.as_slice(), "set {} aid {} from lead {}", set.n, a, lead);
            }
        }
        assert_eq!(s.asserts.total(), 0);
        assert!(!s.is_halted());
    }

    /// QC-PARTY (3.5): the host-statue gate counts players: a live real child
    /// plus the stations it drives; stations of aid 0 or of no owner do not.
    #[test]
    fn host_statue_counts_players_not_devices() {
        // aid 0 + child 1 driving aids 2 and 3: 3 live players, 1 real
        let (mut s, _) = Sequencer::open(2, 0x0F, 32, &[0, 1, 2, 3], true);
        for a in [2u8, 3] {
            s.set_driven(a, 1, a - 2).unwrap();
        }
        assert_eq!(s.driven_owner(2), Some(1));
        assert_eq!(s.driven_owner(1), None);
        assert_eq!(s.set_host_statue(4), Err(SeqError::StatueNotSupported), "3 players < 4");
        assert!(!s.is_statue(0));
        assert!(s.set_host_statue(3).is_ok(), "3 players >= 3");
        // stations of aid 0 never count: 1 real + a station of the host = 1 player
        let (mut t, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        t.set_driven(2, 0, 0).unwrap();
        assert_eq!(t.set_host_statue(2), Err(SeqError::StatueNotSupported));
        // the owner (aid 1) is a K1 statue and takes its station along: child 2 is the only live player
        let (mut u, _) = Sequencer::open(2, 0x0F, 32, &[0, 1, 2, 3], true);
        u.set_driven(3, 1, 0).unwrap();
        u.set_statue(1).unwrap();
        assert_eq!(u.set_host_statue(2), Err(SeqError::StatueNotSupported), "1 player");
        assert!(u.set_host_statue(1).is_ok());
    }

    #[test]
    fn host_statue_refusals_change_nothing() {
        // fewer live children than min_live
        let mut s = hs_seq3();
        assert_eq!(s.set_host_statue(3), Err(SeqError::StatueNotSupported));
        assert!(!s.is_statue(0));
        assert_eq!(s.host_statue_flag2(), None);
        assert_eq!(s.lead_aid(), Some(0));
        // a 2-station room: refused with min_live 2, made with 1
        let (mut t, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        t.add_inputs(0, 0, &[&host_rec(0, 0x09)]).unwrap();
        t.add_inputs(1, 0, &[&kid_rec(1, 0, 0x09)]).unwrap();
        assert_eq!(t.set_host_statue(2), Err(SeqError::StatueNotSupported));
        assert_eq!(t.set_host_statue(0).map(|x| x.1), Ok(0x03), "min_live 0 counts as 1");
        // halted, short records, a K1 statue does not count as live
        let (mut h, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        h.leave(2);
        assert_eq!(h.set_host_statue(1), Err(SeqError::Halted));
        let (mut sh, _) = Sequencer::open(2, 0x07, 16, &[0, 1, 2], true);
        assert_eq!(sh.set_host_statue(1), Err(SeqError::StatueNotSupported));
        let (mut k, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        k.set_statue(2).unwrap();
        assert_eq!(k.set_host_statue(2), Err(SeqError::StatueNotSupported));
        assert!(k.set_host_statue(1).is_ok());
    }

    #[test]
    fn host_statue_takes_the_parents_driven_stations_and_others_follow_the_lead() {
        // the parent owns aid 1; aid 2 owns aid 3; aid 4 is a K1 statue
        let (mut s, _) = Sequencer::open(2, 0x1F, 32, &[0, 1, 2, 3, 4], true);
        s.set_party_owner(0, 1);
        s.set_party_owner(2, 1);
        s.set_driven(1, 0, 0).unwrap();
        s.set_driven(3, 2, 0).unwrap();
        for i in 0..3u64 {
            s.add_party_keys(0, i, 1, &[0x0100 + i as u16]).unwrap();
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_party_keys(2, i, 1, &[0x0200 + i as u16]).unwrap();
            s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap();
            s.add_inputs(4, i, &[&kid_rec(4, i, 0x09)]).unwrap();
        }
        s.set_statue(4).unwrap();
        let before = s.stats.statues;
        let (_, f2) = s.set_host_statue(1).unwrap();
        assert_eq!(f2, 0x1F);
        assert_eq!(s.stats.statues, before + 2, "aid 0 and its driven aid 1");
        assert_eq!(s.statues_bitmap(), 0x13);
        assert_eq!(s.driven_bitmap(), 0x08);
        assert_eq!(s.lead_aid(), Some(2));
        let mut sets = Vec::new();
        for i in 3..20u64 {
            s.add_party_keys(2, i, 1, &[0x0200 + i as u16]).unwrap();
            sets.extend(s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap());
        }
        let after: Vec<&ComposedSet> = sets.iter().filter(|x| x.n >= 5).collect();
        assert!(after.len() >= 10);
        for set in after {
            let lead = &set.data[64..96];
            let rel = |a: usize| set.data[a * 32 + 0x0A] & 1 != 0;
            assert_eq!(&set.data[0..32], host_statue_record(lead, rel(0), 0x1F).as_slice());
            assert_eq!(&set.data[32..64], k1_statue_record(lead, rel(1)).as_slice());
            assert_eq!(&set.data[96..128], party_record(lead, 0x0200 + (set.n - 2) as u16).as_slice());
            assert_eq!(&set.data[128..160], k1_statue_record(lead, rel(4)).as_slice());
        }
        assert_eq!(s.asserts.total(), 0);
    }

    #[test]
    fn host_statue_lead_of_a_set_must_be_due_in_it() {
        // aid 2 is a member from the open, aid 1 joins late: the sets before
        // aid 1 is due take aid 2 as their lead, the later ones aid 1
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 2], true);
        for i in 0..4u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap();
        }
        let (k, j) = s.join(1).unwrap();
        assert_eq!((k, j), (6, 8));
        s.add_inputs(0, 4, &[&host_rec(4, 0x09)]).unwrap();
        s.add_inputs(2, 4, &[&kid_rec(2, 4, 0x09)]).unwrap();
        s.set_host_statue(1).unwrap();
        assert_eq!(s.lead_of(7), Some(2));
        assert_eq!(s.lead_of(8), Some(1));
        let mut sets = Vec::new();
        for i in 5..14u64 {
            sets.extend(s.add_inputs(2, i, &[&kid_rec(2, i, 0x09)]).unwrap());
            // aid 1's input m follows its consumption of set K + m = 6 + m
            sets.extend(s.add_inputs(1, i - 5, &[&kid_rec(1, i - 5, 0x09)]).unwrap());
        }
        assert!(sets.iter().any(|x| x.n == 7) && sets.iter().any(|x| x.n == 10));
        for set in &sets {
            let rel = set.data[0x0A] & 1 != 0;
            let src_aid = if set.n < 8 { 2 } else { 1 };
            let idx = (set.recv_bitmap & ((1u16 << src_aid) - 1)).count_ones() as usize;
            let src = &set.data[idx * 32..idx * 32 + 32];
            assert_eq!(&set.data[0..32], host_statue_record(src, rel, 0x07).as_slice(), "set {}", set.n);
        }
        assert_eq!(s.stats.host_lead_changes, 1);
        assert_eq!(s.asserts.total(), 0);
    }

    // ------------------------------------------------------------ V22 party

    #[test]
    fn party_record_with_no_keys_is_the_k1_released_record() {
        for flag in [0x09u8, 0x0B, 0x0D, 0x0F] {
            let h = host_rec(5, flag);
            assert_eq!(party_record(&h, 0), k1_statue_record(&h, true));
            let r = party_record(&h, 0x2FFF | 0x1000);
            assert_eq!(&r[8..10], &0x2FFFu16.to_le_bytes(), "only PAD_Read's bits");
            let mut want = k1_statue_record(&h, true);
            want[8] = 0xFF;
            want[9] = 0x2F;
            assert_eq!(r, want);
            // the Y1 vrecord of app20/session/party.cpp, byte by byte
            let mut y1 = vec![0u8; 32];
            y1[6] = 3;
            y1[8] = 0xFF;
            y1[9] = 0x2F;
            y1[10] = 0x09 | (flag & 0x06);
            y1[12..16].copy_from_slice(&h[12..16]);
            if flag & 2 != 0 {
                y1[16..32].copy_from_slice(&h[16..32]);
            }
            assert_eq!(r, y1);
        }
    }

    fn owner_rec(aid: u8, i: u64) -> Vec<u8> {
        let mut v = host_rec(i, 0x09);
        v[8] = 0x40 + aid;
        v[0x0B] = 0;
        v
    }

    /// Parent (aid 0) + owner child (aid 1) with two virtual stations
    /// (aids 2, 3) that join late; keys = the owner's PARTY_INPUT of the
    /// input that lands in the same set.
    fn party_seq() -> (Sequencer, u64, u64) {
        let (mut s, _) = Sequencer::open(2, 0x0F, 32, &[0, 1], true);
        s.set_party_owner(1, 2);
        for i in 0..3u64 {
            s.add_inputs(0, i, &[&host_rec(i, if i % 3 == 0 { 0x0B } else { 0x09 })]).unwrap();
            s.add_party_keys(1, i, 2, &[0x10 + i as u16, 0x20 + i as u16]).unwrap();
            s.add_inputs(1, i, &[&owner_rec(1, i)]).unwrap();
        }
        let (k2, j2) = s.join(2).unwrap();
        s.set_driven(2, 1, 0).unwrap();
        let (_, j3) = s.join(3).unwrap();
        s.set_driven(3, 1, 1).unwrap();
        assert_eq!(j3, j2);
        let _ = k2;
        (s, j2, 2)
    }

    #[test]
    fn driven_members_carry_the_owner_keys_of_the_same_set() {
        let (mut s, j, l) = party_seq();
        let mut sets = Vec::new();
        for i in 3..20u64 {
            let h = host_rec(i, if i % 3 == 0 { 0x0B } else { 0x09 });
            sets.extend(s.add_inputs(0, i, &[&h]).unwrap());
            s.add_party_keys(1, i, 2, &[0x10 + i as u16, 0x20 + i as u16]).unwrap();
            sets.extend(s.add_inputs(1, i, &[&owner_rec(1, i)]).unwrap());
        }
        assert_eq!(s.driven_bitmap(), 0x0C);
        let mut seen = 0;
        for set in &sets {
            let host_i = set.n - l;
            let host = &set.data[0..32];
            assert_eq!(host, host_rec(host_i, if host_i % 3 == 0 { 0x0B } else { 0x09 }).as_slice());
            if set.n < j {
                assert_eq!(set.recv_bitmap, 0x03);
                continue;
            }
            assert_eq!(set.recv_bitmap, 0x0F, "set {}", set.n);
            // owner J = L: its input of set n is n - L
            let oi = set.n - l;
            assert_eq!(&set.data[64..96], party_record(host, 0x10 + oi as u16).as_slice(), "set {}", set.n);
            assert_eq!(&set.data[96..128], party_record(host, 0x20 + oi as u16).as_slice());
            seen += 1;
        }
        assert!(seen >= 10, "{}", seen);
        assert_eq!(s.stats.party_records, 2 * seen);
        assert_eq!(s.stats.party_keys_missing, 0);
        assert_eq!(s.asserts.total(), 0);
        // a driven member never sends inputs; late keys are ignored
        assert_eq!(s.add_inputs(2, 0, &[&owner_rec(2, 0)]), Err(SeqError::NotMember));
        let late = s.stats.party_keys_late;
        s.add_party_keys(1, 5, 2, &[1, 1]).unwrap();
        assert_eq!(s.stats.party_keys_late, late + 1);
        assert_eq!(s.add_party_keys(1, 30, 3, &[1, 1, 1]), Err(SeqError::BadLength));
    }

    #[test]
    fn missing_keys_are_zero_and_never_block() {
        let (mut s, j, l) = party_seq();
        let mut sets = Vec::new();
        for i in 3..12u64 {
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
            // no PARTY_INPUT for odd inputs; keys arriving after the input are late
            if i % 2 == 0 {
                s.add_party_keys(1, i, 2, &[7, 8]).unwrap();
            }
            sets.extend(s.add_inputs(1, i, &[&owner_rec(1, i)]).unwrap());
            if i % 2 == 1 {
                s.add_party_keys(1, i, 2, &[9, 9]).unwrap();
            }
        }
        let full: Vec<&ComposedSet> = sets.iter().filter(|x| x.n >= j).collect();
        assert!(full.len() >= 5);
        for set in full {
            let oi = set.n - l;
            let want = if oi % 2 == 0 && oi >= 3 { 7 } else if oi < 3 { 0x10 + oi as u16 } else { 0 };
            assert_eq!(u16::from_le_bytes([set.data[72], set.data[73]]), want, "set {}", set.n);
        }
        assert!(s.stats.party_keys_missing >= 4);
        assert_eq!(s.asserts.total(), 0);
    }

    #[test]
    fn owner_statue_takes_its_virtual_stations_in_the_same_step() {
        let (mut s, _, _) = party_seq();
        for i in 3..8u64 {
            s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap();
            s.add_party_keys(1, i, 2, &[3, 4]).unwrap();
            s.add_inputs(1, i, &[&owner_rec(1, i)]).unwrap();
        }
        let before = s.stats.statues;
        s.set_statue(1).unwrap();
        assert_eq!(s.stats.statues, before + 3);
        assert_eq!(s.statues_bitmap(), 0x0E);
        assert_eq!(s.driven_bitmap(), 0);
        // the parent alone keeps the session going; every slot is a statue record
        let mut sets = Vec::new();
        for i in 8..30u64 {
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        assert!(sets.len() >= 20);
        let last = sets.last().unwrap();
        assert_eq!(last.recv_bitmap, 0x0F);
        let host = &last.data[0..32];
        for a in 1..4 {
            assert_eq!(&last.data[a * 32..a * 32 + 32], k1_statue_record(host, false).as_slice());
        }
        assert_eq!(s.asserts.total(), 0);
    }

    #[test]
    fn parent_owner_and_driven_at_open() {
        // the parent owns aid 1, a member from the open (J = L)
        let (mut s, start) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        assert_eq!(start.len(), 2);
        s.set_party_owner(0, 1);
        s.set_driven(1, 0, 0).unwrap();
        let mut sets = Vec::new();
        for i in 0..6u64 {
            s.add_party_keys(0, i, 1, &[0x0100 + i as u16]).unwrap();
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
        }
        assert_eq!(sets.len(), 6, "a set per parent input, nothing waits");
        for set in &sets {
            assert_eq!(set.recv_bitmap, 0x03);
            let host = &set.data[0..32];
            assert_eq!(&set.data[32..64], party_record(host, 0x0100 + (set.n - 2) as u16).as_slice());
        }
        // a member that already sent an input cannot be driven
        let (mut t, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        t.add_inputs(1, 0, &[&owner_rec(1, 0)]).unwrap();
        assert!(t.set_driven(1, 0, 0).is_err());
        let (mut u, _) = Sequencer::open(2, 0x03, 16, &[0, 1], true);
        assert_eq!(u.set_driven(1, 0, 0), Err(SeqError::StatueNotSupported));
    }

    // ------------------------------------------------ U3I-7 L raise

    /// A BLT2-like record of station `aid`, input `i`: idle TP, the RNG
    /// word of input i (equal on every station), keys / message bits when
    /// asked, and the input index at +0x10 (to follow I3).
    fn rec(aid: u8, i: u64, keys: u16, flag: u8) -> Vec<u8> {
        let mut v = vec![0u8; 32];
        v[6] = 3;
        v[8..10].copy_from_slice(&keys.to_le_bytes());
        v[0x0A] = 0x09 | flag;
        v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
        v[0x10] = aid;
        v[0x11..0x19].copy_from_slice(&i.to_le_bytes());
        v
    }

    fn rec_input(r: &[u8]) -> (u8, u64) {
        (r[0x10], u64::from_le_bytes(r[0x11..0x19].try_into().unwrap()))
    }

    #[test]
    fn record_idle_rule() {
        assert!(record_is_idle(&rec(0, 1, 0, 0)));
        assert!(!record_is_idle(&rec(0, 1, 0x0001, 0)), "a key");
        assert!(!record_is_idle(&rec(0, 1, 0x2000, 0)), "the debug key is a key");
        assert!(record_is_idle(&rec(0, 1, 0x4000, 0)), "bits outside the pad mask are not keys");
        assert!(!record_is_idle(&rec(0, 1, 0, 0x02)), "a message");
        assert!(!record_is_idle(&rec(0, 1, 0, 0x04)), "an RNG-sync request");
        let mut t = rec(0, 1, 0, 0);
        t[4] = 1;
        assert!(!record_is_idle(&t), "a pressed touch with TP written");
        t[0x0A] &= !0x01;
        assert!(record_is_idle(&t), "TP not written: the last touch state stays");
        assert!(!record_is_idle(&[0u8; 16]), "not a BLT2 record");
        // K1 statue records are idle when the parent's bits 1/2 are clear
        assert!(record_is_idle(&k1_statue_record(&rec(0, 3, 0x41, 0), true)));
        assert!(!record_is_idle(&k1_statue_record(&rec(0, 3, 0, 0x02), false)));
    }

    /// Three stations at L = 3 play to set 12 with idle records; a raise of
    /// 2 inserts sets 13 and 14 with every slot absent, moves J by 2, and
    /// the stream carries on: each member's records in input order, exactly
    /// once, input i in set J + i (the new J), I1-I3 never violated
    /// (strict).
    #[test]
    fn raise_l_inserts_absent_sets_and_moves_j() {
        let (mut s, start) = Sequencer::open(3, 0x07, 32, &[0, 1, 2], true);
        let mut sets = start;
        for i in 0..10u64 {
            for a in 0..3u8 {
                sets.extend(s.add_inputs(a, i, &[&rec(a, i, 0, 0)]).unwrap());
            }
        }
        assert_eq!(s.newest(), Some(12));
        assert!(s.newest_is_idle());
        let out = s.raise_l(2).unwrap();
        assert_eq!(out.len(), 2);
        assert_eq!((out[0].n, out[1].n), (13, 14));
        assert!(out.iter().all(|x| x.recv_bitmap == 0 && x.data.is_empty()));
        assert_eq!(out[0].hash, set_hash(13, 0, &[]));
        assert_eq!(s.l, 5);
        for a in 0..3u8 {
            assert_eq!(s.member_kj(a), Some((0, 5)));
        }
        sets.extend(out);
        // play on with keys held (no idle point needed any more)
        for i in 10..30u64 {
            for a in 0..3u8 {
                sets.extend(s.add_inputs(a, i, &[&rec(a, i, 0x10 + a as u16, 0)]).unwrap());
            }
        }
        assert_eq!(s.asserts.total(), 0);
        assert_eq!(s.stats.l_raises, 1);
        assert_eq!(s.stats.l_raise_sets, 2);
        // the stream: consecutive set numbers, input i of every member in
        // set 3 + i before the raise and 5 + i after it
        let mut last: [Option<u64>; 3] = [None; 3];
        for (k, set) in sets.iter().enumerate() {
            assert_eq!(set.n, k as u64);
            for r in set.data.chunks(32) {
                let (a, i) = rec_input(r);
                assert_eq!(set.n, i + if i < 10 { 3 } else { 5 }, "input {} of aid {} in set {}", i, a, set.n);
                assert_eq!(last[a as usize].map_or(0, |x| x + 1), i, "I3: aid {}", a);
                last[a as usize] = Some(i);
            }
        }
        assert_eq!(last, [Some(29), Some(29), Some(29)]);
        // a later station would join with the new lag
        assert_eq!(s.newest(), Some(34));
    }

    #[test]
    fn raise_l_refused_off_an_idle_point_and_above_l_max() {
        let (mut s, _) = Sequencer::open(3, 0x03, 32, &[0, 1], true);
        // in the start sets
        assert!(!s.newest_is_idle());
        assert_eq!(s.raise_l(1), Err(SeqError::RaiseRefused));
        let mut i = 0u64;
        let mut play = |s: &mut Sequencer, k0: u16, f0: u8, k1: u16| {
            s.add_inputs(0, i, &[&rec(0, i, k0, f0)]).unwrap();
            s.add_inputs(1, i, &[&rec(1, i, k1, 0)]).unwrap();
            i += 1;
        };
        play(&mut s, 0, 0, 0x01);
        assert!(!s.newest_is_idle(), "a child holds a key");
        assert_eq!(s.raise_l(1), Err(SeqError::RaiseRefused));
        play(&mut s, 0, 0x02, 0);
        assert!(!s.newest_is_idle(), "the host sends a message");
        play(&mut s, 0, 0x04, 0);
        assert!(!s.newest_is_idle(), "an RNG-sync request");
        play(&mut s, 0, 0, 0);
        assert!(s.newest_is_idle());
        assert_eq!(s.raise_l(0), Err(SeqError::RaiseRefused));
        assert_eq!(s.raise_l(L_MAX - 3 + 1), Err(SeqError::RaiseRefused), "above the 150 ms ceiling");
        assert_eq!(s.raise_l(L_MAX - 3).unwrap().len() as u32, L_MAX - 3);
        assert_eq!(s.l, L_MAX);
        // the newest set is now an inserted one: no further raise from it
        assert!(!s.newest_is_idle());
        assert_eq!(s.asserts.total(), 0);
        // a non-BLT2 record length never raises
        let (mut s2, _) = Sequencer::open(2, 0x01, 16, &[0], true);
        for i in 0..5u64 {
            s2.add_inputs(0, i, &[&[0u8; 16][..]]).unwrap();
        }
        assert!(!s2.newest_is_idle());
    }

    /// Inputs already received for sets not composed yet (the slowest
    /// member is behind) simply land k sets later.
    #[test]
    fn raise_l_moves_pending_inputs_with_j() {
        let (mut s, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        for i in 0..6u64 {
            s.add_inputs(0, i, &[&rec(0, i, 0, 0)]).unwrap();
            s.add_inputs(1, i, &[&rec(1, i, 0, 0)]).unwrap();
        }
        // the parent is 2 inputs ahead (as far as causality lets it: it
        // has consumed sets 6 and 7)
        for i in 6..8u64 {
            assert!(s.add_inputs(0, i, &[&rec(0, i, 0, 0)]).unwrap().is_empty());
        }
        assert_eq!(s.newest(), Some(7));
        let out = s.raise_l(1).unwrap();
        assert_eq!(out.len(), 1);
        assert_eq!(out[0].n, 8);
        // having consumed the inserted set 8, the parent sends input 8
        assert!(s.add_inputs(0, 8, &[&rec(0, 8, 0, 0)]).unwrap().is_empty());
        let mut more = Vec::new();
        for i in 6..9u64 {
            more.extend(s.add_inputs(1, i, &[&rec(1, i, 0, 0)]).unwrap());
        }
        assert_eq!(more.iter().map(|x| x.n).collect::<Vec<_>>(), vec![9, 10, 11]);
        for set in &more {
            assert_eq!(set.recv_bitmap, 0x03);
            for r in set.data.chunks(32) {
                assert_eq!(rec_input(r).1 + 3, set.n);
            }
        }
        assert_eq!(s.asserts.total(), 0);
    }

    /// K1 and V22: a statue and driven members keep mirroring the parent's
    /// record of the same set across a raise (all J move together).
    #[test]
    fn raise_l_keeps_statue_and_driven_records_on_the_parents_set() {
        // K1
        let (mut s, _) = Sequencer::open(2, 0x07, 32, &[0, 1, 2], true);
        for i in 0..4u64 {
            for a in 0..3u8 {
                s.add_inputs(a, i, &[&rec(a, i, 0, 0)]).unwrap();
            }
        }
        s.set_statue(2).unwrap();
        let mut sets = Vec::new();
        for i in 4..10u64 {
            for a in 0..2u8 {
                sets.extend(s.add_inputs(a, i, &[&rec(a, i, 0, 0)]).unwrap());
            }
        }
        assert!(s.newest_is_idle(), "statue records of an idle parent are idle");
        sets.extend(s.raise_l(3).unwrap());
        for i in 10..20u64 {
            for a in 0..2u8 {
                sets.extend(s.add_inputs(a, i, &[&rec(a, i, 0x40, 0)]).unwrap());
            }
        }
        assert_eq!(s.asserts.total(), 0);
        let mut absent = 0;
        for set in &sets {
            if set.recv_bitmap == 0 {
                absent += 1;
                continue;
            }
            assert_eq!(set.recv_bitmap, 0x07);
            let host = &set.data[0..32];
            let statue = &set.data[64..96];
            assert_eq!(&statue[0x0C..0x10], &host[0x0C..0x10], "set {}: statue RNG word = the parent's of the same set", set.n);
        }
        assert_eq!(absent, 3);
        // V22
        let (mut s, j, _l) = party_seq();
        let mut sets = Vec::new();
        let idle_host = |i: u64| {
            let mut h = host_rec(i, 0x09);
            h[8] = 0;
            h[4] = 0;
            h
        };
        let idle_owner = |i: u64| {
            let mut v = idle_host(i);
            v[0x0B] = 0;
            v
        };
        for i in 3..12u64 {
            sets.extend(s.add_inputs(0, i, &[&idle_host(i)]).unwrap());
            s.add_party_keys(1, i, 2, &[0, 0]).unwrap();
            sets.extend(s.add_inputs(1, i, &[&idle_owner(i)]).unwrap());
        }
        assert!(s.newest_is_idle(), "driven records with no keys are idle");
        let before = s.member_kj(2).unwrap().1;
        assert_eq!(before, j);
        sets.extend(s.raise_l(1).unwrap());
        assert_eq!(s.member_kj(2).unwrap().1, j + 1);
        for i in 12..20u64 {
            sets.extend(s.add_inputs(0, i, &[&host_rec(i, 0x09)]).unwrap());
            s.add_party_keys(1, i, 2, &[0x10 + i as u16, 0x20 + i as u16]).unwrap();
            sets.extend(s.add_inputs(1, i, &[&owner_rec(1, i)]).unwrap());
        }
        assert_eq!(s.asserts.total(), 0);
        for set in sets.iter().filter(|x| x.recv_bitmap == 0x0F) {
            let host = &set.data[0..32];
            let owner = &set.data[32..64];
            // the owner's input index is its RNG word's source: host_rec(i)
            let i = (0..64u64).find(|i| host_rec(*i, 0x09)[0x0C..0x10] == owner[0x0C..0x10]).unwrap();
            let d2 = &set.data[64..96];
            assert_eq!(&d2[0x0C..0x10], &host[0x0C..0x10]);
            if i >= 12 {
                assert_eq!(u16::from_le_bytes([d2[8], d2[9]]), 0x10 + i as u16, "set {}: the owner's keys of the same set", set.n);
            }
        }
    }

    // ------------------------------------------------ U3I-7 L lower (round mode)

    /// Plays inputs `from..to` of every aid in `aids` (records from `mk`),
    /// collecting the composed sets.
    fn play(s: &mut Sequencer, aids: &[u8], from: u64, to: u64, mk: &dyn Fn(u8, u64) -> Vec<u8>, sets: &mut Vec<ComposedSet>) {
        for i in from..to {
            for &a in aids {
                sets.extend(s.add_inputs(a, i, &[&mk(a, i)]).unwrap());
            }
        }
    }

    /// Three stations at L = 5 play idle to set 14; a lowering armed there
    /// drops the three inputs due in set 15 (input 10 of each, all idle),
    /// moves J one set earlier, and set 15 then carries input 11. Every
    /// other input is composed exactly once, in order; the lag is 5 before
    /// and 4 after; I1-I3 hold (strict); every member's re-send of a dropped
    /// input is a plain duplicate.
    #[test]
    fn lower_l_drops_one_idle_input_per_member_and_moves_j() {
        let (mut s, start) = Sequencer::open(5, 0x07, 32, &[0, 1, 2], true);
        let mut sets = start;
        play(&mut s, &[0, 1, 2], 0, 10, &|a, i| rec(a, i, 0, 0), &mut sets);
        assert_eq!(s.newest(), Some(14));
        assert_eq!(s.arm_lower(), Ok(15));
        assert_eq!(s.lower_armed(), Some(15));
        assert_eq!(s.arm_lower(), Err(SeqError::LowerRefused), "one at a time");
        // inputs 10 (due in set 15) arrive idle: dropped, nothing composed yet
        for a in 0..3u8 {
            assert!(s.add_inputs(a, 10, &[&rec(a, 10, 0, 0)]).unwrap().is_empty());
        }
        assert_eq!(s.take_lower_outcome(), Some(LowerOutcome::Done { n: 15, from: 5, to: 4, dropped: 3 }));
        assert_eq!(s.take_lower_outcome(), None);
        assert_eq!(s.lower_armed(), None);
        assert_eq!(s.l, 4);
        for a in 0..3u8 {
            assert_eq!(s.member_kj(a), Some((0, 4)));
            // a re-send of the dropped input: a duplicate, no violation
            assert!(s.add_inputs(a, 10, &[&rec(a, 10, 0, 0)]).unwrap().is_empty());
        }
        play(&mut s, &[0, 1, 2], 11, 30, &|a, i| rec(a, i, 0x10 + a as u16, 0), &mut sets);
        assert_eq!(s.asserts.total(), 0);
        assert_eq!((s.stats.l_lowers, s.stats.l_lower_inputs, s.stats.l_lower_cancelled), (1, 3, 0));
        let mut last: [Option<u64>; 3] = [None; 3];
        for (k, set) in sets.iter().enumerate() {
            assert_eq!(set.n, k as u64, "consecutive sets");
            for r in set.data.chunks(32) {
                let (a, i) = rec_input(r);
                assert_eq!(set.n, i + if i < 10 { 5 } else { 4 }, "input {} of aid {} in set {}", i, a, set.n);
                let want = match last[a as usize] {
                    None => 0,
                    Some(9) => 11, // input 10 was dropped
                    Some(x) => x + 1,
                };
                assert_eq!(i, want, "aid {}", a);
                last[a as usize] = Some(i);
            }
        }
        assert_eq!(last, [Some(29), Some(29), Some(29)]);
        assert_eq!(s.newest(), Some(33));
        // a station joining now gets the new lag
        let (mut s2, _) = Sequencer::open(3, 0x03, 32, &[0], true);
        let mut v = Vec::new();
        play(&mut s2, &[0], 0, 5, &|a, i| rec(a, i, 0, 0), &mut v);
        s2.arm_lower().unwrap();
        play(&mut s2, &[0], 5, 6, &|a, i| rec(a, i, 0, 0), &mut v);
        assert_eq!(s2.l, 2);
        let (k, j) = s2.join(1).unwrap();
        assert_eq!(j - k, 2);
    }

    /// An input due in the armed set that is not idle (a key, a message, an
    /// RNG-sync request, a pressed touch) cancels the lowering: the set is
    /// composed as usual and L stays.
    #[test]
    fn lower_l_cancelled_when_an_input_is_not_idle() {
        for (keys, flag) in [(0x01u16, 0u8), (0, 0x02), (0, 0x04)] {
            let (mut s, start) = Sequencer::open(4, 0x03, 32, &[0, 1], true);
            let mut sets = start;
            play(&mut s, &[0, 1], 0, 6, &|a, i| rec(a, i, 0, 0), &mut sets);
            let n = s.arm_lower().unwrap();
            assert_eq!(n, 10);
            sets.extend(s.add_inputs(0, 6, &[&rec(0, 6, 0, 0)]).unwrap());
            sets.extend(s.add_inputs(1, 6, &[&rec(1, 6, keys, flag)]).unwrap());
            assert_eq!(s.take_lower_outcome(), Some(LowerOutcome::Cancelled { n: 10 }));
            assert_eq!(s.l, 4);
            assert_eq!(sets.last().unwrap().n, 10);
            assert_eq!(rec_input(&sets.last().unwrap().data[32..64]), (1, 6));
            assert_eq!(s.stats.l_lower_cancelled, 1);
            assert_eq!(s.asserts.total(), 0);
        }
        // a touch pressed with TP written
        let (mut s, _) = Sequencer::open(4, 0x01, 32, &[0], true);
        let mut sets = Vec::new();
        play(&mut s, &[0], 0, 6, &|a, i| rec(a, i, 0, 0), &mut sets);
        s.arm_lower().unwrap();
        let mut t = rec(0, 6, 0, 0);
        t[4] = 1;
        s.add_inputs(0, 6, &[&t]).unwrap();
        assert_eq!(s.take_lower_outcome(), Some(LowerOutcome::Cancelled { n: 10 }));
    }

    /// Refused off an idle point (keys in the newest set, the start sets), at
    /// L_MIN, and for non-BLT2 records; a raise cancels an armed lowering.
    #[test]
    fn lower_l_refusals_and_a_raise_cancels_it() {
        let (mut s, _) = Sequencer::open(3, 0x03, 32, &[0, 1], true);
        assert_eq!(s.arm_lower(), Err(SeqError::LowerRefused), "start sets");
        let mut sets = Vec::new();
        play(&mut s, &[0, 1], 0, 4, &|a, i| rec(a, i, if a == 1 { 0x20 } else { 0 }, 0), &mut sets);
        assert_eq!(s.arm_lower(), Err(SeqError::LowerRefused), "a key in the newest set");
        play(&mut s, &[0, 1], 4, 6, &|a, i| rec(a, i, 0, 0), &mut sets);
        let n = s.arm_lower().unwrap();
        s.raise_l(1).unwrap();
        assert_eq!(s.take_lower_outcome(), Some(LowerOutcome::Cancelled { n }));
        assert_eq!(s.lower_armed(), None);
        assert_eq!(s.l, 4);
        let (mut s2, _) = Sequencer::open(2, 0x03, 32, &[0, 1], true);
        let mut v = Vec::new();
        play(&mut s2, &[0, 1], 0, 4, &|a, i| rec(a, i, 0, 0), &mut v);
        assert_eq!(s2.arm_lower(), Err(SeqError::LowerRefused), "L_MIN");
        let (mut s3, _) = Sequencer::open(3, 0x01, 16, &[0], true);
        for i in 0..5u64 {
            s3.add_inputs(0, i, &[&[0u8; 16][..]]).unwrap();
        }
        assert_eq!(s3.arm_lower(), Err(SeqError::LowerRefused), "not a BLT2 record");
    }

    /// K1 and V22 across a lowering: the statue keeps mirroring the
    /// parent's record of the same set, driven members carry the owner's
    /// keys of the same set; the statue's dropped record is rebuilt.
    #[test]
    fn lower_l_keeps_statue_and_driven_records_on_the_parents_set() {
        let (mut s, _) = Sequencer::open(4, 0x07, 32, &[0, 1, 2], true);
        let mut sets = Vec::new();
        play(&mut s, &[0, 1, 2], 0, 4, &|a, i| rec(a, i, 0, 0), &mut sets);
        s.set_statue(2).unwrap();
        play(&mut s, &[0, 1], 4, 12, &|a, i| rec(a, i, 0, 0), &mut sets);
        assert!(s.newest_is_idle());
        s.arm_lower().unwrap();
        // input 12 (due in the armed set 16) idle, then keys held
        play(&mut s, &[0, 1], 12, 13, &|a, i| rec(a, i, 0, 0), &mut sets);
        play(&mut s, &[0, 1], 13, 24, &|a, i| rec(a, i, 0x40, 0), &mut sets);
        assert!(matches!(s.take_lower_outcome(), Some(LowerOutcome::Done { n: 16, dropped: 3, .. })), "parent, child, statue");
        assert_eq!(s.asserts.total(), 0);
        for set in &sets {
            assert_eq!(set.recv_bitmap, 0x07);
            assert_eq!(&set.data[64 + 0x0C..64 + 0x10], &set.data[0x0C..0x10], "set {}: statue RNG word", set.n);
        }
        // V22
        let (mut s, j, _l) = party_seq();
        let idle_host = |i: u64| {
            let mut h = host_rec(i, 0x09);
            h[8] = 0;
            h[4] = 0;
            h
        };
        let idle_owner = |i: u64| {
            let mut v = idle_host(i);
            v[0x0B] = 0;
            v
        };
        let mut sets = Vec::new();
        for i in 3..12u64 {
            sets.extend(s.add_inputs(0, i, &[&idle_host(i)]).unwrap());
            s.add_party_keys(1, i, 2, &[0, 0]).unwrap();
            sets.extend(s.add_inputs(1, i, &[&idle_owner(i)]).unwrap());
        }
        // party_seq runs at L = 2: raise once, so there is a step to lower
        assert!(s.newest_is_idle());
        sets.extend(s.raise_l(1).unwrap());
        for i in 12..15u64 {
            sets.extend(s.add_inputs(0, i, &[&idle_host(i)]).unwrap());
            s.add_party_keys(1, i, 2, &[0, 0]).unwrap();
            sets.extend(s.add_inputs(1, i, &[&idle_owner(i)]).unwrap());
        }
        assert!(s.newest_is_idle());
        let n = s.arm_lower().unwrap();
        let due = n - s.member_kj(0).unwrap().1;
        assert_eq!(due, 15);
        for i in 15..24u64 {
            // the input due in the armed set: idle, no keys, so it is dropped
            let h = if i == due { idle_host(i) } else { host_rec(i, 0x09) };
            sets.extend(s.add_inputs(0, i, &[&h]).unwrap());
            let k = if i == due { [0, 0] } else { [0x10 + i as u16, 0x20 + i as u16] };
            s.add_party_keys(1, i, 2, &k).unwrap();
            let o = if i == due { idle_owner(i) } else { owner_rec(1, i) };
            sets.extend(s.add_inputs(1, i, &[&o]).unwrap());
        }
        assert!(matches!(s.take_lower_outcome(), Some(LowerOutcome::Done { dropped: 4, from: 3, to: 2, .. })), "parent, owner, two driven");
        assert_eq!(s.member_kj(2).unwrap().1, j);
        assert_eq!(s.asserts.total(), 0);
        for set in sets.iter().filter(|x| x.recv_bitmap == 0x0F) {
            let host = &set.data[0..32];
            let owner = &set.data[32..64];
            let i = (0..64u64).find(|i| host_rec(*i, 0x09)[0x0C..0x10] == owner[0x0C..0x10]).unwrap();
            let d2 = &set.data[64..96];
            assert_eq!(&d2[0x0C..0x10], &host[0x0C..0x10]);
            if i > due {
                assert_eq!(u16::from_le_bytes([d2[8], d2[9]]), 0x10 + i as u16, "set {}: the owner's keys of the same set", set.n);
            }
        }
    }

    #[test]
    fn l_table_matches_plan() {
        // PLAN §3.6 table: RTT_q <=25 -> 2, 40 -> 3, 60 -> 5, 80 -> 6,
        // 100 -> 7, 150 -> 10; the 150 ms ceiling caps the last row at 9
        let t = [(25.0, 2, 2), (40.0, 3, 3), (60.0, 5, 5), (80.0, 6, 6), (100.0, 7, 7), (150.0, 10, 9)];
        for (rtt, raw, capped) in t {
            assert_eq!(l_from_rtt_quantile_uncapped(rtt), raw, "rtt {}", rtt);
            assert_eq!(l_from_rtt_quantile(rtt), capped, "rtt {}", rtt);
        }
    }
}
