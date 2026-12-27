//! SEY-5: the relay's spectator core (frozen protocol `docs/v31/SEY_PROTOCOL.md`
//! on `w9/sey4`; rulings 112, 140, 144, 150, 161 s09, 166; this job's report
//! `docs/v35/SEY-5.md`).
//!
//! A spectator watches a running match of a dedicated-server room by
//! rebuilding it from the room's official DataSharing sets. It is never one
//! of the 8 players: no seat, no input, no part in L, K1, host migration,
//! late fill, bets or voice, and the players' datagrams are byte-identical
//! with and without spectators (tests/spectate.rs).
//!
//! Layout (a child module of `relay`, like `vstation`, so every hook there
//! is one line and nothing in the members' code moves):
//! - spectator tickets, sessions and links live here ([`RelaySpect`]), never
//!   in `Room.slot_session`, the association tables, `slot_aid`, the seat
//!   map, `slot_hist`, the members' backlog or `Relay::sessions`; a
//!   spectator's drop never reaches `drop_session`, `RoomEmpty` or a K1 /
//!   host-statue decision;
//! - capture: [`on_push`] (the `push_ring` hook) copies every composed set
//!   into the open session's small pending list (`RoomDs::spect`, only for
//!   rooms the lobby made watchable with [`Relay::set_spect`]); the setup
//!   block (`on_round`), the association tables (PARENT_STATE MAC, the
//!   children's MACs and ASSOC_REQ SSIDs, the MB request pieces from their
//!   port-1 replies, the V22 virtual stations alike), the open and the
//!   match events (CLOSE, JOIN, LEFT, K1, HOST_STATUE, PARENT_LOST);
//! - the store: per room and session an ordered list of items (closed
//!   batches of one encoder, setup blocks, association tables, events) in
//!   the order the lane sends them (§5.4), with the caps of §6 (16 MiB per
//!   room, 64 MiB per relay: oldest chunks go first). The set codec is a
//!   seam ([`crate::spect_codec`]), SPLR v1 since SEY-6;
//! - fan-out: every flush, after the members' datagrams, each spectator's
//!   cursor queues what its bounds allow (§5.5, §5.8): catch-up records only
//!   below 256 KiB queued + unacked and within 128 KiB/s (1 MiB/s for the
//!   relay), live batches always; above 512 KiB BYE QUEUE_CAP.
//!
//! With `RelayConfig::spectate` off nothing here runs: no ticket exists, the
//! hooks return at their first line, `RoomDs::spect` is `None` and the
//! relay's datagrams, events and counters are those of v35/int.
//!
//! Personal data (§13, ruling 140 item 1): the setup block (friend tokens),
//! the MACs, the lobby request data (names, colours) and SSIDs live only in
//! this RAM store for the life of the session; nothing here logs them.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::net::SocketAddr;

use super::{PathState, Relay, RelayEvent, RoomDs};
use crate::dsseq;
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::rng::Rng;
use crate::spect_codec::{EncoderFactory, SetEncoder};
use crate::spect_wire::*;
use crate::transport::*;

/// Composed sets kept between two drains of the pending list (a drain runs
/// at every poll and flush, i.e. after every received datagram; this is a
/// safety valve: past it the session's capture stops and late spectators
/// get NO_HISTORY).
pub const PENDING_MAX: usize = 1024;
/// Spectator tickets on the relay at most (8 per relay room).
pub const TICKETS_MAX: usize = 1024;
/// BSS tables kept per room (the lobby's and the match's of the newest
/// parent sessions).
const BSS_KEEP: usize = 4;
const SETUPS_MAX: usize = 16;
const ASSOCS_MAX: usize = 64;
const EVENTS_MAX: usize = 1024;
/// Accounting overhead per stored item (struct, deque slot).
const ITEM_OVERHEAD: usize = 64;
/// After ROOM_END the session waits this long for the ack, then BYE.
const CLOSING_US: u64 = 2_000_000;
/// A spectator sends ECHO after 150 ms without traffic (§5.7); the relay
/// only needs T_drop.
const CATCHUP_BURST_DIV: u64 = 4;

#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct SpectCounters {
    pub hello_rx: u64,
    pub hello_ok: u64,
    pub hello_unknown_ticket: u64,
    /// the ticket is a spectator ticket without the flag, or the flag on a
    /// member's ticket (§5.1: dropped silently, counted)
    pub hello_flag_mismatch: u64,
    pub hello_rate_limited: u64,
    pub hello_bad_tag: u64,
    pub hello_stale: u64,
    pub hello_retransmit: u64,
    /// no member has bound yet: no answer, the spectator resends
    pub hello_no_build: u64,
    pub reject_version: u64,
    pub reject_room_closed: u64,
    pub reject_build: u64,
    pub reject_full: u64,
    pub tickets_added: u64,
    pub tickets_refused: u64,
    pub rx_dgrams: u64,
    pub tx_dgrams: u64,
    pub tx_bytes: u64,
    pub drop_left: u64,
    pub drop_timeout: u64,
    pub drop_protocol: u64,
    pub drop_queue_cap: u64,
    pub drop_replaced: u64,
    pub drop_room_closed: u64,
    pub drop_removed: u64,
    pub requests: u64,
    pub opens_sent: u64,
    pub resumes: u64,
    pub no_history: u64,
    pub sets_records: u64,
    pub catchup_records: u64,
    pub live_records: u64,
    pub record_bytes: u64,
    pub sessions_captured: u64,
    pub batches: u64,
    pub setups: u64,
    pub assocs: u64,
    pub events: u64,
    pub chunks_pruned: u64,
    pub pending_lost: u64,
    pub path_validated: u64,
    /// REJOIN-1: returning-station tickets added, REJOIN_READY received / answered LIVE / refused, keys received /
    /// taken, drives stopped (the session dropped or was replaced)
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_tickets: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_ready: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_live: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_refused: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_keys_rx: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_keys_taken: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub rejoin_stops: u64,
    /// BOT-1 (`--takeover on`): newcomers' tickets, TAKE_READYs, seats given / refused, seats named by the parent
    #[serde(skip_serializing_if = "is_zero")]
    pub take_tickets: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub take_ready: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub take_live: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub take_refused: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub take_done: u64,
    /// B5-1 (`--replays on`): sessions handed to the replay writer, not handed (incomplete: pruned or broken store),
    /// dropped (the relay's capture budget was full)
    #[serde(skip_serializing_if = "is_zero")]
    pub b5_captures: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub b5_incomplete: u64,
    #[serde(skip_serializing_if = "is_zero")]
    pub b5_dropped: u64,
}

fn is_zero(v: &u64) -> bool {
    *v == 0
}

impl SpectCounters {
    pub fn is_zero(&self) -> bool {
        *self == SpectCounters::default()
    }
}

/// `RoomDs::spect`: composed sets of the open session not yet in the store
/// (n, recv_bitmap, data, composition time).
#[derive(Default)]
pub struct Pending {
    sets: Vec<(u32, u16, Vec<u8>, u64)>,
    lost: u64,
}

/// The `push_ring` hook (every composed set of every path: input, open,
/// K1 / host statue, L raise, B15, party). Nothing without a capture.
#[inline]
pub(super) fn on_push(ds: &mut RoomDs, set: &dsseq::ComposedSet, origin: u64) {
    if let Some(p) = ds.spect.as_mut() {
        if p.sets.len() < PENDING_MAX {
            p.sets.push((set.n as u32, set.recv_bitmap, set.data.clone(), origin));
        } else {
            p.lost += 1;
        }
    }
}

struct SpectTicket {
    ticket: Ticket,
    room: u32,
    spect: u8,
    live: Option<u64>,
    last_hello_ms: u64,
    retired: VecDeque<u64>,
    /// verified HELLOs (`hello_burst` / `hello_per_s`): charged only after the tag verified (SEC-5 rule, K11)
    bucket: (f64, u64),
    /// HELLOs whose tag FAILED (`hello_fail_burst` / `hello_fail_per_s`): peeked before the tag check, charged on a
    /// failure (SEC1-15, K11), so forged HELLOs naming the ticket id cannot drain `bucket`
    fail_bucket: (f64, u64),
    /// REJOIN-1: Some(aid) = a returning station's ticket for that seat (the lobby's RejoinRoom)
    rejoin: Option<u8>,
    /// 3.6 DURUM-ROLE: the ticket's seed role (`crate::seed_wire::seed_role`; NONE unless `--seed on`)
    seed: u8,
}

/// One BSS of the room (§5.3 SPEC_ASSOC): the parent's MAC, each child's MAC,
/// its ASSOC_REQ SSID (match) and its MB request pieces (lobby).
#[derive(Clone)]
struct BssTab {
    psid: Option<u64>,
    parent_mac: [u8; 6],
    mask: u8,
    macs: [[u8; 6]; 8],
    ssid: [[u8; SSID_LEN]; 8],
    mb: [[u8; 30]; 8],
    mb_pieces: [u8; 8],
}

impl BssTab {
    fn new(psid: Option<u64>) -> Self {
        BssTab {
            psid,
            parent_mac: [0; 6],
            mask: 0,
            macs: [[0; 6]; 8],
            ssid: [[0; SSID_LEN]; 8],
            mb: [[0; 30]; 8],
            mb_pieces: [0; 8],
        }
    }

    fn table(&self, bss: u32, kind: u8) -> AssocTable {
        let mut entries = [([0u8; 6], [0u8; 30]); 8];
        entries[0].0 = self.parent_mac;
        for a in 1..8usize {
            if self.mask & (1 << a) == 0 {
                continue;
            }
            entries[a].0 = self.macs[a];
            if kind == table_kind::MATCH {
                entries[a].1[..SSID_LEN].copy_from_slice(&self.ssid[a]);
            } else if self.mb_pieces[a] == 0x1F {
                entries[a].1 = self.mb[a];
            }
        }
        AssocTable { bss_epoch: bss, aid_mask: self.mask | 1, kind, entries }
    }
}

#[derive(Clone)]
enum Item {
    Batch { first_n: u32, count: u16, flags: u8, t_us: u64, data: Vec<u8> },
    Setup { at_n: u32, block: Vec<u8> },
    Assoc(SpecAssoc),
    Event(SpecEvent),
}

impl Item {
    fn bytes(&self) -> usize {
        ITEM_OVERHEAD
            + match self {
                Item::Batch { data, .. } => data.len(),
                Item::Setup { block, .. } => block.len(),
                Item::Assoc(a) => a.tables.len() * ASSOC_TABLE_BYTES,
                Item::Event(_) => 16,
            }
    }
}

struct OpenBatch {
    first_n: u32,
    last_n: u32,
    count: u16,
    t_us: u64,
    started_us: u64,
    chunk_start: bool,
}

/// One DataSharing session of a room as the lane sends it.
struct SessStore {
    serial: u32,
    open: SpecOpen,
    open_us: u64,
    newest: Option<u32>,
    closed: bool,
    broken: bool,
    items: VecDeque<Item>,
    /// absolute index of `items[0]` (items before it were pruned)
    base: usize,
    enc: Box<dyn SetEncoder>,
    batch: Option<OpenBatch>,
    /// the chunk the encoder is in (None: the next set resets it)
    chunk: Option<u32>,
    fresh_chunk: bool,
    /// (absolute index, item) of every setup block and association table,
    /// kept past pruning for a resume
    setups: Vec<(usize, u32, Vec<u8>)>,
    assocs: Vec<(usize, SpecAssoc)>,
    events: usize,
    bytes: usize,
}

impl SessStore {
    fn end(&self) -> usize {
        self.base + self.items.len()
    }
    fn live_n(&self) -> u32 {
        self.newest.unwrap_or(0)
    }

    fn push_item(&mut self, it: Item, c: &mut SpectCounters) -> usize {
        self.bytes += it.bytes();
        match &it {
            Item::Batch { .. } => c.batches += 1,
            Item::Setup { .. } => c.setups += 1,
            Item::Assoc(_) => c.assocs += 1,
            Item::Event(_) => c.events += 1,
        }
        self.items.push_back(it);
        self.items.len() - 1 + self.base
    }

    fn close_batch(&mut self, c: &mut SpectCounters) -> usize {
        let Some(b) = self.batch.take() else { return 0 };
        let mut data = self.enc.take_batch();
        // SEY-6: the store counts data.len(); a batch must not keep a larger
        // block (Splr1 hands out exact copies; this covers any encoder)
        data.shrink_to_fit();
        if data.is_empty() {
            return 0;
        }
        let mut flags = 0;
        if b.chunk_start {
            flags |= sets_flags::CHUNK_START;
        }
        if (b.first_n % CHUNK_SETS + b.count as u32) % CHUNK_SETS == 0 {
            flags |= sets_flags::CHUNK_END;
        }
        let before = self.bytes;
        self.push_item(Item::Batch { first_n: b.first_n, count: b.count, flags, t_us: b.t_us, data }, c);
        self.bytes - before
    }

    /// One composed set (n consecutive within a session). Returns the bytes
    /// added to the store.
    fn add_set(&mut self, n: u32, bitmap: u16, data: &[u8], t: u64, c: &mut SpectCounters) -> usize {
        self.newest = Some(n);
        if self.broken || self.closed {
            return 0;
        }
        let mut added = 0;
        let chunk = n / CHUNK_SETS;
        // a gap or another chunk ends the open batch first
        if let Some(b) = self.batch.as_ref() {
            if b.last_n.wrapping_add(1) != n || Some(chunk) != self.chunk {
                added += self.close_batch(c);
            }
        }
        if self.chunk != Some(chunk) {
            self.enc.reset();
            self.chunk = Some(chunk);
            self.fresh_chunk = n % CHUNK_SETS == 0;
        }
        if self.batch.is_none() {
            let chunk_start = std::mem::take(&mut self.fresh_chunk);
            self.batch = Some(OpenBatch {
                first_n: n,
                last_n: n,
                count: 0,
                t_us: t.saturating_sub(self.open_us),
                started_us: t,
                chunk_start,
            });
        }
        self.enc.push(self.open.ds_epoch, n, bitmap, self.open.data_len, data);
        if self.enc.failed() {
            // SEY-6: a set the codec cannot carry (never from the capture,
            // whose sets pass ds_slots_ok): drop the open batch, stop here
            self.broken = true;
            self.batch = None;
            self.enc.take_batch();
            return added;
        }
        if let Some(b) = self.batch.as_mut() {
            b.count += 1;
            b.last_n = n;
        }
        if n % CHUNK_SETS == CHUNK_SETS - 1 {
            added += self.close_batch(c);
            self.chunk = None;
        } else if self.enc.open_len() >= BATCH_SOFT_MAX {
            added += self.close_batch(c);
        }
        added
    }

    /// Drop the oldest chunk: every item up to and including the first
    /// batch that ends a chunk (all items when none does). The setup blocks
    /// and association tables stay in `setups` / `assocs` for a resume.
    /// Returns the bytes freed.
    fn prune_front(&mut self) -> usize {
        let before = self.bytes;
        while let Some(it) = self.items.pop_front() {
            self.bytes -= it.bytes();
            self.base += 1;
            if let Item::Batch { flags, .. } = it {
                if flags & sets_flags::CHUNK_END != 0 {
                    break;
                }
            }
        }
        before - self.bytes
    }

    /// The item index where chunk `c` starts (its first batch), if stored.
    fn chunk_index(&self, c: u32) -> Option<usize> {
        self.items.iter().position(|it| {
            matches!(it, Item::Batch { first_n, flags, .. } if *first_n == c * CHUNK_SETS && flags & sets_flags::CHUNK_START != 0)
        }).map(|i| i + self.base)
    }
}

/// One closed batch as [`store_batches`] returns it: (first_n, count,
/// SPEC_SETS flags, codec bytes).
pub type StoreBatch = (u32, u16, u8, Vec<u8>);

/// SEY-6 evidence and tests: the real session store (its batch and chunk
/// rules and the session encoder) over a recorded set stream `(n, bitmap,
/// data, composition time us)`, with a relay poll after every set (the
/// 100 ms close), then the session end. Nothing else of the relay runs.
#[doc(hidden)]
pub fn store_batches(enc: Box<dyn SetEncoder>, ds_epoch: u32, data_len: u16, sets: &[(u32, u16, Vec<u8>, u64)]) -> Vec<StoreBatch> {
    let mut c = SpectCounters::default();
    let open = SpecOpen {
        ds_epoch, bss_epoch: 0, port: 15, l: 2, aid_bitmap: 1, data_len, ds_flags: 0, host_engine: 0,
        spec_flags: 0, codec: enc.codec_id(), first_n: 0, live_n: 0,
    };
    let mut st = SessStore {
        serial: 1, open, open_us: sets.first().map_or(0, |s| s.3), newest: None, closed: false, broken: false,
        items: VecDeque::new(), base: 0, enc, batch: None, chunk: None, fresh_chunk: false,
        setups: Vec::new(), assocs: Vec::new(), events: 0, bytes: 0,
    };
    for (n, bm, data, t) in sets {
        st.add_set(*n, *bm, data, *t, &mut c);
        if st.batch.as_ref().map_or(false, |b| *t >= b.started_us + BATCH_US) {
            st.close_batch(&mut c);
        }
    }
    st.close_batch(&mut c);
    st.items
        .into_iter()
        .filter_map(|i| match i {
            Item::Batch { first_n, count, flags, data, .. } => Some((first_n, count, flags, data)),
            _ => None,
        })
        .collect()
}

struct SpectRoom {
    watch8: [u8; 8],
    /// REPLAY-SIMID: the match parent's sim8 (`set_spect_sim`), reset by every `set_spect`
    sim8: Option<[u8; 8]>,
    host_engine: u8,
    /// spectator index -> ticket id
    slots: [Option<[u8; 16]>; 8],
    bss: BTreeMap<u32, BssTab>,
    pending_setup: Option<Vec<u8>>,
    next_serial: u32,
    sessions: VecDeque<SessStore>,
    open: Option<u32>,
    bytes: usize,
}

impl SpectRoom {
    fn store(&self, serial: u32) -> Option<&SessStore> {
        self.sessions.iter().find(|s| s.serial == serial)
    }
    fn store_mut(&mut self, serial: u32) -> Option<&mut SessStore> {
        self.sessions.iter_mut().find(|s| s.serial == serial)
    }
    fn open_store_mut(&mut self) -> Option<&mut SessStore> {
        let s = self.open?;
        self.store_mut(s)
    }

    /// Table 0 = the match BSS `bss`, table 1 = the newest older BSS of the
    /// same parent session (the Download Play lobby) when known.
    fn assoc_tables(&self, bss: u32) -> Vec<AssocTable> {
        let Some(m) = self.bss.get(&bss) else {
            return vec![BssTab::new(None).table(bss, table_kind::MATCH)];
        };
        let mut v = vec![m.table(bss, table_kind::MATCH)];
        if let Some((lb, l)) = self.bss.range(..bss).rev().find(|(_, t)| t.psid == m.psid) {
            v.push(l.table(*lb, table_kind::LOBBY));
        }
        v
    }

    fn tab_mut(&mut self, bss: u32, psid: Option<u64>) -> &mut BssTab {
        let fresh = self.bss.get(&bss).map_or(true, |t| t.psid != psid);
        if fresh {
            self.bss.insert(bss, BssTab::new(psid));
            while self.bss.len() > BSS_KEEP {
                let k = *self.bss.keys().next().unwrap();
                if k == bss {
                    break;
                }
                self.bss.remove(&k);
            }
        }
        self.bss.get_mut(&bss).unwrap()
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SState {
    Bound,
    /// start the first session with a serial >= `min` once it is open
    Wait { min: u32 },
    Stream { serial: u32, next: usize, live: bool },
    /// ROOM_END queued; BYE ROOM_CLOSED once acked or at `until`
    Closing { until: u64 },
}

pub struct SpectSession {
    id: u64,
    addr: SocketAddr,
    link: Link,
    path: PathState,
    room: u32,
    spect: u8,
    ticket_id: [u8; 16],
    state: SState,
    /// R records waiting for the link's window (type, body)
    backlog: VecDeque<(u8, Vec<u8>)>,
    backlog_bytes: usize,
    /// SPEC_REQs (REJOIN-1: and REJOIN_READYs) by rseq until the link delivers them in order
    req_side: BTreeMap<u32, Up>,
    items: Vec<OutItem>,
    bucket: (f64, u64),
    /// REJOIN-1: Some(aid) = a returning station's session (from its ticket); `rejoin_from` = the set its seat takes
    /// its keys from (after REJOIN_LIVE)
    rejoin: Option<u8>,
    rejoin_from: Option<u64>,
    /// 3.6 A-YERINE-GEC (H-120): when the next [`RelayEvent::SpectRtt`] of a driving session is due (0 = not armed yet)
    rtt_due: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SDrop {
    Left,
    Timeout,
    Protocol,
    QueueCap,
    Replaced,
    RoomClosed,
    Removed,
}

pub struct RelaySpect {
    sessions: HashMap<u64, SpectSession>,
    tickets: HashMap<[u8; 16], SpectTicket>,
    rooms: HashMap<u32, SpectRoom>,
    pub counters: SpectCounters,
    rand: Option<Rng>,
    hello_ip: crate::util::RateTable,
    store_bytes: usize,
    relay_bucket: (f64, u64),
    /// The session encoder: SPLR v1 (SEY-6); tests may pick the stand-in.
    pub encoder: EncoderFactory,
    /// Store caps (defaults STORE_ROOM_MAX / STORE_RELAY_MAX; tests shrink them).
    pub room_max: usize,
    pub relay_max: usize,
    /// B5-1: the server's own recordings (off unless `Relay::replays_enable`)
    b5: b5::B5State,
    /// 3.6 DURUM-ROLE: the round-start state transfer (nothing unless `--seed on`)
    seed: seed::SeedState,
    /// 3.7 P-LANCAST: cast rooms and their sources (nothing unless `--lan-cast on`)
    cast: cast::CastState,
}

impl RelaySpect {
    pub(super) fn new(cfg: &super::RelayConfig) -> Self {
        RelaySpect {
            sessions: HashMap::new(),
            tickets: HashMap::new(),
            rooms: HashMap::new(),
            counters: SpectCounters::default(),
            rand: None,
            // its own per-source table: spectators never use the members' budget
            hello_ip: crate::util::RateTable::new(256, cfg.hello_burst, cfg.hello_per_s),
            store_bytes: 0,
            relay_bucket: (0.0, 0),
            encoder: crate::spect_codec::default_encoder,
            room_max: STORE_ROOM_MAX,
            relay_max: STORE_RELAY_MAX,
            b5: b5::B5State::default(),
            seed: seed::SeedState::default(),
            cast: cast::CastState::default(),
        }
    }

    fn fill(&mut self, b: &mut [u8]) {
        match self.rand.as_mut() {
            Some(r) => r.fill(b),
            None => crate::util::os_random(b),
        }
    }

    fn bound_in_room(&self, room: Option<u32>) -> usize {
        self.sessions
            .values()
            .filter(|s| room.map_or(true, |r| s.room == r) && !matches!(s.state, SState::Closing { .. }))
            .filter(|s| !self.cast.sess.contains_key(&s.id)) // 3.7 P-LANCAST: a cast source is no spectator
            .count()
    }
}

fn take_bytes(b: &mut (f64, u64), now: u64, per_s: u64, n: usize) -> bool {
    let burst = (per_s / CATCHUP_BURST_DIV) as f64;
    if b.1 == 0 {
        b.0 = burst;
    } else {
        let dt = now.saturating_sub(b.1) as f64 / 1e6;
        b.0 = (b.0 + dt * per_s as f64).min(burst);
    }
    b.1 = now.max(1);
    if b.0 >= n as f64 {
        b.0 -= n as f64;
        true
    } else {
        false
    }
}

fn refund(b: &mut (f64, u64), n: usize) {
    b.0 += n as f64;
}

/// The sub-packets of an MP frame (`[wmHeader][body]`, wm_hle make_port_packet;
/// the first header is the frame's own): (port, contents). Stops at the
/// first inconsistency.
pub fn subpackets(f: &[u8]) -> Vec<(u8, &[u8])> {
    let mut out = Vec::new();
    if f.len() < 2 {
        return out;
    }
    let le16 = |b: &[u8], i: usize| u16::from_le_bytes([b[i], b[i + 1]]);
    let wmh = le16(f, 0);
    let d = &f[2..];
    let (mut rest, mut pos) = (d.len() as isize, 0usize);
    let mut first = true;
    while rest > 0 {
        let hdr = if first {
            first = false;
            wmh
        } else {
            if pos + 2 > d.len() {
                break;
            }
            let h = le16(d, pos);
            pos += 2;
            rest -= 2;
            h
        };
        let mut len = ((hdr & 0xFF) as usize) << 1;
        if len == 0 {
            len = 512;
        }
        let (dstf, seqf) = (hdr & 0x1000 != 0, hdr & 0x800 != 0);
        let plen = len + if seqf { 2 } else { 0 } + if dstf { 2 } else { 0 };
        rest -= plen as isize;
        if rest < 0 || pos + len > d.len() {
            break;
        }
        out.push((((hdr >> 8) & 0xF) as u8, &d[pos..pos + len]));
        pos += plen;
    }
    out
}

/// The parent's port-14 type-1 setup block (first and last fragment, 0x128
/// bytes) in an MP frame (ported from `w9/sey2` `spectap::find_setup_block`).
pub fn find_setup_block(f: &[u8]) -> Option<Vec<u8>> {
    for (port, body) in subpackets(f) {
        if port == 14 && body.len() >= 8 + SETUP_BYTES {
            let ty = u16::from_le_bytes([body[0], body[1]]);
            let fl = u16::from_le_bytes([body[2], body[3]]);
            let total = u32::from_le_bytes([body[4], body[5], body[6], body[7]]) as usize;
            if ty == 1 && fl & 3 == 3 && total == SETUP_BYTES {
                return Some(body[8..8 + SETUP_BYTES].to_vec());
            }
        }
    }
    None
}

/// A child's MB request piece in its reply frame: type 7, piece 0..4, six
/// bytes (vstation `mb_message`).
pub fn find_mb_piece(f: &[u8]) -> Option<(usize, [u8; 6])> {
    for (port, body) in subpackets(f) {
        if port == 1 && body.len() >= 8 && body[0] == 7 && body[1] < 5 {
            let mut p = [0u8; 6];
            p.copy_from_slice(&body[2..8]);
            return Some((body[1] as usize, p));
        }
    }
    None
}

impl Relay {
    // ------------------------------------------------------------ public API

    /// Tests: deterministic spectator challenges (members keep their own
    /// randomness, so their datagrams never depend on spectators).
    pub fn spect_seed(&mut self, seed: u64) {
        self.spect.rand = Some(Rng::new(seed ^ 0x5E15_0005));
    }

    pub(super) fn spect_has(&self, sid: u64) -> bool {
        self.spect.sessions.contains_key(&sid)
    }

    /// Tests: smaller store caps (bytes per room, per relay).
    pub fn spect_store_caps(&mut self, room: usize, relay: usize) {
        self.spect.room_max = room;
        self.spect.relay_max = relay;
    }

    pub fn spect_counters(&self) -> &SpectCounters {
        &self.spect.counters
    }

    /// Bound spectator sessions (relay-wide).
    pub fn spect_session_count(&self) -> usize {
        self.spect.sessions.len()
    }

    /// SEY-7 seam (`match_age_s` = live_n / 59.8261): the newest composed
    /// set of the room's open, captured session.
    pub fn spect_live_n(&self, room: u32) -> Option<u32> {
        let r = self.spect.rooms.get(&room)?;
        r.store(r.open?)?.newest
    }

    /// Bytes in the spectator store (all rooms) and of one room.
    pub fn spect_store_bytes(&self, room: Option<u32>) -> usize {
        match room {
            None => self.spect.store_bytes,
            Some(r) => self.spect.rooms.get(&r).map_or(0, |x| x.bytes),
        }
    }

    /// SEY-7's `RelayCmd::SetSpect` (at StartGame, right after OpenRoom): the
    /// match parent's watch8 and engine make the relay room watchable. Only
    /// with `--spectate on` on a dedicated relay. Returns whether it applied.
    pub fn set_spect(&mut self, room: u32, watch8: [u8; 8], engine: u8) -> bool {
        // REJOIN-LAN: a LAN relay is watchable-for-returns only: it needs `--rejoin on` (the lobby adds no plain spectator there)
        if !self.cfg.spectate || !(self.cfg.mode == mode::DEDICATED || self.cfg.rejoin) || !host_engine::valid(engine) {
            return false;
        }
        if !self.rooms.contains_key(&room) {
            return false;
        }
        let r = self.spect.rooms.entry(room).or_insert_with(|| SpectRoom {
            watch8,
            sim8: None,
            host_engine: engine,
            slots: [None; 8],
            bss: BTreeMap::new(),
            pending_setup: None,
            next_serial: 1,
            sessions: VecDeque::new(),
            open: None,
            bytes: 0,
        });
        r.watch8 = watch8;
        r.sim8 = None; // REPLAY-SIMID: a match whose parent sends no sim8 is keyed by watch8 only
        r.host_engine = engine;
        true
    }

    /// REPLAY-SIMID's `RelayCmd::SetSpectSim` (right after SetSpect): the match parent's sim8, which the stored match of this
    /// room's sessions carries (B5_PROTOCOL §B.8, key "sim8"). Only for a room `set_spect` made watchable. Returns whether
    /// it applied. Nothing on the wire of members or spectators changes.
    pub fn set_spect_sim(&mut self, room: u32, sim8: [u8; 8]) -> bool {
        match self.spect.rooms.get_mut(&room) {
            Some(r) => {
                r.sim8 = Some(sim8);
                true
            }
            None => false,
        }
    }

    /// SEY-7's `RelayCmd::AddSpectator`: the ticket of spectator `spect`
    /// (0..7) for relay room `room`, valid until the room closes. A newer
    /// ticket for the same index replaces the older one (its session ends).
    pub fn add_spectator(&mut self, now: u64, room: u32, spect: u8, ticket: Ticket) -> bool {
        if !self.cfg.spectate {
            return false;
        }
        let ok = (spect as usize) < SPECT_PER_ROOM
            && self.spect.rooms.contains_key(&room)
            && !self.tickets.contains_key(&ticket.id)
            && (self.spect.tickets.len() < TICKETS_MAX || self.spect.tickets.contains_key(&ticket.id));
        if !ok {
            self.spect.counters.tickets_refused += 1;
            return false;
        }
        self.remove_spectator(now, room, spect);
        if let Some(r) = self.spect.rooms.get_mut(&room) {
            r.slots[spect as usize] = Some(ticket.id);
        }
        self.spect.tickets.insert(
            ticket.id,
            SpectTicket { ticket, room, spect, live: None, last_hello_ms: 0, retired: VecDeque::new(), bucket: (0.0, 0), fail_bucket: (0.0, 0), rejoin: None, seed: 0 },
        );
        self.spect.counters.tickets_added += 1;
        true
    }

    /// REJOIN-1's `RelayCmd::AddRejoiner` (the lobby's RejoinRoom, `docs/v35/REJOIN-1.md`): a spectator ticket of index
    /// `spect` for relay room `room` whose session may drive seat `aid` (a K1 statue child, or aid 0 under a host
    /// statue) once it reaches the live edge (REJOIN_READY). Only with `--rejoin on` (and `--spectate on`). A newer
    /// ticket for the same index replaces the older one (its session ends, its drive stops).
    pub fn add_rejoiner(&mut self, now: u64, room: u32, spect: u8, ticket: Ticket, aid: u8) -> bool {
        // BOT-1: TAKE_AID = a newcomer's ticket (`--takeover on` only); its TAKE_READY gets it a seat
        let take = aid == TAKE_AID && self.cfg.takeover;
        if !self.cfg.rejoin || (aid > MAX_AID && !take) {
            return false;
        }
        if take {
            self.spect.counters.take_tickets += 1;
        }
        let id = ticket.id;
        if !self.add_spectator(now, room, spect, ticket) {
            return false;
        }
        if let Some(t) = self.spect.tickets.get_mut(&id) {
            t.rejoin = Some(aid);
        }
        self.spect.counters.rejoin_tickets += 1;
        true
    }

    /// SEY-7's `RelayCmd::RemoveSpectator` (LeaveSpectate, poll timeout).
    pub fn remove_spectator(&mut self, now: u64, room: u32, spect: u8) {
        self.seed_forget(room, spect); // 3.6 DURUM-ROLE: its newcomer / uploader state goes with the ticket
        let Some(id) = self.spect.rooms.get_mut(&room).and_then(|r| r.slots.get_mut(spect as usize)?.take()) else {
            return;
        };
        if let Some(t) = self.spect.tickets.remove(&id) {
            if let Some(sid) = t.live {
                self.spect_drop(now, sid, SDrop::Removed);
            }
        }
    }

    // ------------------------------------------------------------ capture hooks

    /// The pending list of a new DataSharing session (`RoomDs::spect`): only
    /// in a watchable room.
    pub(super) fn spect_pending_for(&self, room: u32) -> Option<Box<Pending>> {
        (self.cfg.spectate && self.spect.rooms.contains_key(&room)).then(Box::default)
    }

    /// The parent's DS_OPEN was applied (`room.ds` is set): a new session
    /// store, its open fields, association tables and a waiting setup block.
    pub(super) fn spect_ds_open(&mut self, now: u64, room_id: u32, d: &DsOpen, bitmap: u16, l: u32) {
        if !self.cfg.spectate {
            return;
        }
        let bss = self.rooms.get(&room_id).map_or(0, |r| r.bss_epoch);
        let enc = (self.spect.encoder)();
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let serial = r.next_serial;
        r.next_serial += 1;
        let open = SpecOpen {
            ds_epoch: d.ds_epoch,
            bss_epoch: bss,
            port: d.port,
            l: l.clamp(1, 16) as u8,
            aid_bitmap: bitmap,
            data_len: d.data_len,
            ds_flags: d.flags & ds_open_flags::KNOWN,
            host_engine: r.host_engine,
            spec_flags: 0,
            codec: enc.codec_id(),
            first_n: 0,
            live_n: 0,
        };
        let mut st = SessStore {
            serial,
            open,
            open_us: now,
            newest: None,
            closed: false,
            broken: false,
            items: VecDeque::new(),
            base: 0,
            enc,
            batch: None,
            chunk: None,
            fresh_chunk: false,
            setups: Vec::new(),
            assocs: Vec::new(),
            events: 0,
            bytes: 0,
        };
        let a = SpecAssoc { ds_epoch: d.ds_epoch, at_n: 0, tables: r.assoc_tables(bss) };
        let i = st.push_item(Item::Assoc(a.clone()), &mut spect.counters);
        st.assocs.push((i, a));
        if let Some(block) = r.pending_setup.take() {
            let i = st.push_item(Item::Setup { at_n: 0, block: block.clone() }, &mut spect.counters);
            st.setups.push((i, 0, block));
        }
        spect.counters.sessions_captured += 1;
        let b = st.bytes;
        r.sessions.push_back(st);
        r.open = Some(serial);
        r.bytes += b;
        spect.store_bytes += b;
        self.spect_drain(room_id);
    }

    /// Move the pending sets of `room_id`'s open session into its store.
    fn spect_drain(&mut self, room_id: u32) {
        let Relay { rooms, spect, .. } = self;
        let Some(ds) = rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else { return };
        let Some(p) = ds.spect.as_mut() else { return };
        if p.sets.is_empty() && p.lost == 0 {
            return;
        }
        let sets = std::mem::take(&mut p.sets);
        let lost = std::mem::take(&mut p.lost);
        let epoch = ds.epoch;
        // REJOIN-1: a returning station streams this room: every drain closes the batch (one set per SPEC_SETS live)
        let per_set = spect.sessions.values().any(|s| s.room == room_id && s.rejoin.is_some());
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let Some(st) = r.open_store_mut().filter(|s| s.open.ds_epoch == epoch) else { return };
        if lost > 0 {
            st.broken = true;
            spect.counters.pending_lost += lost;
        }
        let mut added = 0;
        for (n, bm, data, t) in sets {
            added += st.add_set(n, bm, &data, t, &mut spect.counters);
        }
        if per_set {
            added += st.close_batch(&mut spect.counters);
        }
        r.bytes += added;
        spect.store_bytes += added;
        if added > 0 {
            self.spect_bound(room_id);
        }
    }

    /// Close the open batch of `room_id`'s session (drained first).
    fn spect_cut(&mut self, room_id: u32) {
        self.spect_drain(room_id);
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let Some(st) = r.open_store_mut() else { return };
        let b = st.close_batch(&mut spect.counters);
        r.bytes += b;
        spect.store_bytes += b;
    }

    fn spect_push(&mut self, room_id: u32, it: Item) {
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let Some(st) = r.open_store_mut() else { return };
        if let Item::Event(_) = &it {
            if st.events >= EVENTS_MAX {
                return;
            }
            st.events += 1;
        }
        let before = st.bytes;
        let i = st.push_item(it.clone(), &mut spect.counters);
        match it {
            Item::Setup { at_n, block } => {
                st.setups.push((i, at_n, block));
            }
            Item::Assoc(a) => {
                st.assocs.push((i, a));
                if st.assocs.len() > ASSOCS_MAX {
                    st.assocs.remove(1);
                }
            }
            _ => {}
        }
        let add = st.bytes - before;
        r.bytes += add;
        spect.store_bytes += add;
    }

    /// A match event of the open session, after the batch that holds its set.
    pub(super) fn spect_event(&mut self, room_id: u32, kind: u8, aid: u8, reason: u8, arg: u32, n: Option<u64>) {
        if !self.cfg.spectate {
            return;
        }
        self.spect_cut(room_id);
        let Some((epoch, newest)) =
            self.spect.rooms.get_mut(&room_id).and_then(|r| r.open_store_mut()).map(|s| (s.open.ds_epoch, s.live_n()))
        else {
            return;
        };
        let n = n.map_or(newest, |x| x as u32);
        self.spect_push(room_id, Item::Event(SpecEvent { ds_epoch: epoch, n, kind, aid, reason, arg }));
    }

    /// `ds_close` (before the session leaves the room): the last batch, then
    /// CLOSE with the final set.
    pub(super) fn spect_ds_close(&mut self, room_id: u32, reason: u8) {
        if !self.cfg.spectate || self.rooms.get(&room_id).map_or(true, |r| r.ds.is_none()) {
            return;
        }
        self.spect_event(room_id, ev::CLOSE, ev::NO_AID, reason, 0, None);
        self.seed_room_end(room_id, crate::seed_wire::status::MATCH_END); // 3.6 DURUM-ROLE
        self.b5_session_end(room_id); // B5-1: the closed session to the replay writer (`--replays on` only)
        if let Some(r) = self.spect.rooms.get_mut(&room_id) {
            if let Some(st) = r.open_store_mut() {
                st.closed = true;
            }
            r.open = None;
        }
        self.spect_gc(room_id);
    }

    /// K1 / host statue (`sets`: the sets the decision unblocked; the event's
    /// n is the first of them, else the newest).
    pub(super) fn spect_statue(&mut self, room_id: u32, kind: u8, aid: u8, sets: &[dsseq::ComposedSet]) {
        if self.cfg.spectate {
            self.spect_event(room_id, kind, aid, 0, 0, sets.first().map(|s| s.n));
            if kind == ev::HOST_STATUE {
                self.seed_room_end(room_id, crate::seed_wire::status::HOST_GONE); // 3.6 DURUM-ROLE: host migration
            }
        }
    }

    /// A member joined the running session late (K = `k`).
    pub(super) fn spect_join(&mut self, room_id: u32, aid: u8, k: u64) {
        if self.cfg.spectate {
            self.spect_event(room_id, ev::JOIN, aid, 0, k.min(u32::MAX as u64) as u32, None);
        }
    }

    /// A child (lobby slot `slot`) disassociates natively (no statue).
    pub(super) fn spect_child_left(&mut self, room_id: u32, slot: u8, origin: u8) {
        if !self.cfg.spectate {
            return;
        }
        if let Some(aid) = self.rooms.get(&room_id).and_then(|r| r.slot_aid[slot as usize]) {
            self.spect_aid_left(room_id, aid, origin);
        }
    }

    pub(super) fn spect_aid_left(&mut self, room_id: u32, aid: u8, origin: u8) {
        if !self.cfg.spectate || !(1..=MAX_AID).contains(&aid) {
            return;
        }
        let member = self.rooms.get(&room_id).and_then(|r| r.ds.as_ref()).map_or(false, |d| d.seq.member_kj(aid).is_some());
        if member {
            self.spect_event(room_id, ev::LEFT, aid, origin.min(disassoc_origin::RELAY_RESET), 0, None);
        }
    }

    /// The parent was lost without a statue while its session ran.
    pub(super) fn spect_parent_lost(&mut self, room_id: u32) {
        if self.cfg.spectate && self.rooms.get(&room_id).map_or(false, |r| r.ds.is_some()) {
            self.spect_event(room_id, ev::PARENT_LOST, 0, 0, 0, None);
            self.seed_room_end(room_id, crate::seed_wire::status::HOST_GONE); // 3.6 DURUM-ROLE
        }
    }

    /// PARENT_STATE STARTED of the parent: its MAC for aid 0 of that BSS.
    pub(super) fn spect_parent_started(&mut self, room_id: u32, bss: u32, mac: [u8; 6]) {
        if !self.cfg.spectate {
            return;
        }
        let psid = self.rooms.get(&room_id).and_then(|r| r.parent_sid());
        if let Some(r) = self.spect.rooms.get_mut(&room_id) {
            r.tab_mut(bss, psid).parent_mac = mac;
        }
    }

    /// The parent accepted a child (aid, its ASSOC_REQ's MAC and SSID).
    pub(super) fn spect_assoc(&mut self, room_id: u32, bss: u32, aid: u8, mac: [u8; 6], ssid: [u8; SSID_LEN]) {
        if !self.cfg.spectate || !(1..=MAX_AID).contains(&aid) {
            return;
        }
        let psid = self.rooms.get(&room_id).and_then(|r| r.parent_sid());
        let Some(r) = self.spect.rooms.get_mut(&room_id) else { return };
        let t = r.tab_mut(bss, psid);
        t.mask |= 1 << aid;
        t.macs[aid as usize] = mac;
        t.ssid[aid as usize] = ssid;
        // a later association in the open session's BSS: the table again
        let (epoch, open_bss, last) = match r.open_store_mut() {
            Some(s) => (s.open.ds_epoch, s.open.bss_epoch, s.assocs.last().map(|x| x.1.tables.clone())),
            None => return,
        };
        if open_bss != bss {
            return;
        }
        let tables = r.assoc_tables(bss);
        if last.as_ref() == Some(&tables) {
            return;
        }
        self.spect_cut(room_id);
        let at_n = self.spect.rooms.get_mut(&room_id).and_then(|r| r.open_store_mut()).map_or(0, |s| s.live_n());
        self.spect_push(room_id, Item::Assoc(SpecAssoc { ds_epoch: epoch, at_n, tables }));
    }

    /// A child's (or a virtual station's) reply packets to the parent: its
    /// MB request pieces in that BSS.
    pub(super) fn spect_reply(&mut self, room_id: u32, bss: u32, aid: u8, pkts: &[WmPacket]) {
        if !self.cfg.spectate || !(1..=MAX_AID).contains(&aid) {
            return;
        }
        let Some(r) = self.spect.rooms.get_mut(&room_id) else { return };
        for p in pkts {
            if let Some((piece, b)) = find_mb_piece(&p.data) {
                let Some(t) = r.bss.get_mut(&bss) else { return };
                t.mb[aid as usize][6 * piece..6 * piece + 6].copy_from_slice(&b);
                t.mb_pieces[aid as usize] |= 1 << piece;
            }
        }
    }

    /// A parent WM_ROUND (after its checks): a setup block in it.
    pub(super) fn spect_round(&mut self, room_id: u32, r: &WmRound) {
        if !self.cfg.spectate || !self.spect.rooms.contains_key(&room_id) {
            return;
        }
        for p in &r.pkts {
            let Some(block) = find_setup_block(&p.data) else { continue };
            let open = self.spect.rooms.get_mut(&room_id).and_then(|x| x.open_store_mut()).map(|s| s.setups.last().map(|x| x.2.clone()));
            match open {
                Some(last) => {
                    if last.as_deref() == Some(&block[..]) {
                        continue;
                    }
                    let n = self.spect.rooms.get_mut(&room_id).and_then(|x| x.open_store_mut()).map_or(0, |s| {
                        if s.setups.len() >= SETUPS_MAX {
                            u32::MAX
                        } else {
                            s.live_n()
                        }
                    });
                    if n == u32::MAX {
                        continue;
                    }
                    self.spect_cut(room_id);
                    self.spect_push(room_id, Item::Setup { at_n: n, block });
                }
                None => {
                    if let Some(x) = self.spect.rooms.get_mut(&room_id) {
                        x.pending_setup = Some(block);
                    }
                }
            }
        }
    }

    /// `close_room`: SPEC_EVENT ROOM_END to every spectator of the room, then
    /// BYE ROOM_CLOSED; the room's tickets and store go.
    pub(super) fn spect_close_room(&mut self, now: u64, room_id: u32) {
        if !self.cfg.spectate {
            return;
        }
        self.b5_room_closing(room_id); // B5-1: a session still open when the room closes (`--replays on` only)
        self.seed_close_room(room_id); // 3.6 DURUM-ROLE
        self.cast_close_room(room_id); // 3.7 P-LANCAST
        let newest = self.spect.rooms.get(&room_id).and_then(|r| r.sessions.back()).map_or(0, |s| s.live_n());
        let body = SpectRecord::Event(SpecEvent { ds_epoch: 0, n: newest, kind: ev::ROOM_END, aid: ev::NO_AID, reason: 0, arg: 0 }).encode_body();
        let sids: Vec<u64> = self.spect.sessions.values().filter(|s| s.room == room_id).map(|s| s.id).collect();
        for sid in sids {
            if let Some(s) = self.spect.sessions.get_mut(&sid) {
                s.backlog.clear();
                s.backlog_bytes = 0;
                s.backlog.push_back((srt::SPEC_EVENT, body.clone()));
                s.backlog_bytes += body.len();
                s.state = SState::Closing { until: now + CLOSING_US };
            }
        }
        if let Some(r) = self.spect.rooms.remove(&room_id) {
            self.spect.store_bytes -= r.bytes;
            for id in r.slots.iter().flatten() {
                self.spect.tickets.remove(id);
            }
        }
        self.spect.tickets.retain(|_, t| t.room != room_id);
    }

    /// Store caps (§6): the room's oldest chunks go first; the relay's cap
    /// prunes the largest room.
    fn spect_bound(&mut self, room_id: u32) {
        loop {
            let over_room = self.spect.rooms.get(&room_id).map_or(false, |r| r.bytes > self.spect.room_max);
            let target = if over_room {
                Some(room_id)
            } else if self.spect.store_bytes > self.spect.relay_max {
                self.spect.rooms.iter().max_by_key(|(id, r)| (r.bytes, std::cmp::Reverse(**id))).map(|(id, _)| *id)
            } else {
                None
            };
            let Some(t) = target else { break };
            if !self.spect_prune(t) {
                break;
            }
        }
    }

    fn spect_prune(&mut self, room_id: u32) -> bool {
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return false };
        let Some(st) = r.sessions.iter_mut().find(|s| !s.items.is_empty()) else { return false };
        let freed = st.prune_front();
        if freed == 0 {
            return false;
        }
        spect.counters.chunks_pruned += 1;
        r.bytes -= freed;
        spect.store_bytes -= freed;
        true
    }

    /// Drop the closed sessions of a room that no spectator streams.
    fn spect_gc(&mut self, room_id: u32) {
        let streamed: Vec<u32> = self
            .spect
            .sessions
            .values()
            .filter(|s| s.room == room_id)
            .filter_map(|s| match s.state {
                SState::Stream { serial, .. } => Some(serial),
                _ => None,
            })
            .collect();
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let mut freed = 0;
        r.sessions.retain(|s| {
            let keep = !s.closed || streamed.contains(&s.serial);
            if !keep {
                freed += s.bytes;
            }
            keep
        });
        r.bytes -= freed;
        spect.store_bytes -= freed;
    }

    // ------------------------------------------------------------ HELLO

    /// A HELLO the members' decoder refused: true when it is a spectator
    /// HELLO (flags SPECTATOR); it is then fully handled here.
    pub(super) fn spect_hello(&mut self, now: u64, src: SocketAddr, h: &Header, data: &[u8]) -> bool {
        // SEC-3 (B2W/3): only proto, flags and the ticket id are clear; the rest is read after the tag verified
        if hello_flags(data) != Some(HELLO_FLAG_SPECTATOR) {
            return false;
        }
        let Some(tid) = hello_ticket_id(data) else {
            return false;
        };
        self.spect.counters.hello_rx += 1;
        if !self.spect.tickets.contains_key(&tid) {
            if self.tickets.contains_key(&tid) {
                self.spect.counters.hello_flag_mismatch += 1;
            } else {
                self.spect.counters.hello_unknown_ticket += 1;
            }
            return true;
        }
        if self.cfg.hello_per_ip && !self.spect.hello_ip.allow(now, crate::util::limit_key(src.ip())) {
            self.spect.counters.hello_rate_limited += 1;
            return true;
        }
        // K11 (SEC-5 / SEC1-15): peek the failed-tag budget (a copy: a HELLO that verifies costs nothing), for
        // every source; it is charged below only when the tag check FAILS
        let (fburst, frate) = (self.cfg.hello_fail_burst, self.cfg.hello_fail_per_s);
        let (ticket, room_id, spect, live, rejoin) = {
            let t = self.spect.tickets.get(&tid).unwrap();
            let mut peek = t.fail_bucket;
            if !crate::util::bucket_take(&mut peek, now, fburst, frate) {
                self.spect.counters.hello_rate_limited += 1;
                return true;
            }
            (t.ticket.clone(), t.room, t.spect, t.live, t.rejoin)
        };
        let sid = h.session_id;
        let keys = ticket.session_keys(sid);
        let Some(plain) = keys.c2s.open_datagram(data) else {
            self.spect.counters.hello_bad_tag += 1;
            if let Some(t) = self.spect.tickets.get_mut(&tid) {
                crate::util::bucket_take(&mut t.fail_bucket, now, fburst, frate);
            }
            return true;
        };
        let Ok(hello) = decode_spect_hello(payload_of(&plain)) else {
            // authentic but malformed: dropped (the members' path counts it as malformed)
            self.counters.malformed += 1;
            return true;
        };
        // authenticated: now the verified-HELLO bucket (K11: before, it was charged before the tag check)
        {
            let (burst, rate) = (self.cfg.hello_burst, self.cfg.hello_per_s);
            let t = self.spect.tickets.get_mut(&hello.ticket_id).unwrap();
            if !crate::util::bucket_take(&mut t.bucket, now, burst, rate) {
                self.spect.counters.hello_rate_limited += 1;
                return true;
            }
        }
        // retransmission for the live session: WELCOME again
        if live == Some(sid) {
            let mut w = spect_welcome(if self.cast_ticket(&tid) { 0 } else { spect }, mode::DEDICATED, (self.cfg.t_drop_us / 1000) as u32); // 3.7 P-LANCAST: a cast source's WELCOME names index 0 (the decoders take 0..7) // REJOIN-LAN: the spectator lane's WELCOME names the dedicated lane on a LAN relay too (the decoders require it)
            w.server_flags |= self.seed_welcome_flags(&tid); // 3.6 DURUM-ROLE
            let Some(s) = self.spect.sessions.get_mut(&sid) else { return true };
            if s.link.precheck(h.seq) {
                if let Ok(info) = s.link.receive(now, h, data) {
                    if src == s.addr || info.newest {
                        self.spect_note_source(sid, src, info.newest, data.len());
                        self.spect.counters.hello_retransmit += 1;
                        if let Some(s) = self.spect.sessions.get_mut(&sid) {
                            s.items.push(control(&Record::Welcome(w)));
                        }
                    }
                }
            }
            return true;
        }
        {
            let t = &self.spect.tickets[&hello.ticket_id];
            if t.retired.contains(&sid) || hello.client_time_ms <= t.last_hello_ms {
                self.spect.counters.hello_stale += 1;
                return true;
            }
        }
        // K11 (SEC1-12): a time far ahead of the relay's clock (authenticated, so the refusal is answered; dedicated
        // servers only: `hello_future_ms` is 0 = off on a LAN relay, as for members). Not recorded as last_hello_ms.
        if self.cfg.hello_future_ms > 0 && hello.client_time_ms > crate::util::unix_ms().saturating_add(self.cfg.hello_future_ms) {
            self.spect.counters.hello_stale += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::STALE_HELLO);
            return true;
        }
        if self.sessions.contains_key(&sid) || self.spect.sessions.contains_key(&sid) {
            self.spect.counters.hello_stale += 1;
            return true;
        }
        if hello.proto != PROTO_VERSION {
            self.spect.counters.reject_version += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::VERSION);
            return true;
        }
        let cast = self.cast_ticket(&hello.ticket_id); // 3.7 P-LANCAST: the cast source gives a cast room its build
        if cast && self.rooms.contains_key(&room_id) && !self.cast_hello_build(room_id, hello.watch8, hello.rom_sha1) {
            self.spect.counters.reject_build += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::BUILD_MISMATCH);
            return true;
        }
        let Some(room) = self.rooms.get(&room_id) else {
            self.spect.counters.reject_room_closed += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::ROOM_CLOSED);
            return true;
        };
        let Some((_, rom)) = room.build else {
            // no member bound yet: no answer, nothing kept (the spectator resends)
            self.spect.counters.hello_no_build += 1;
            return true;
        };
        let watch8 = self.spect.rooms.get(&room_id).map(|r| r.watch8);
        if watch8 != Some(hello.watch8) || rom != hello.rom_sha1 {
            self.spect.counters.reject_build += 1;
            self.send_reject(now, src, &ticket, sid, reject_reason::BUILD_MISMATCH);
            return true;
        }
        // caps 8 / 32 count bound spectators; the session it replaces is not counted
        let replacing = live.map_or(0, |l| (self.spect.sessions.contains_key(&l) && !self.cast_session(l)) as usize);
        if !cast
            && (self.spect.bound_in_room(Some(room_id)).saturating_sub(replacing) >= SPECT_PER_ROOM
                || self.spect.bound_in_room(None).saturating_sub(replacing) >= SPECT_PER_SERVER)
        {
            self.spect.counters.reject_full += 1;
            self.send_reject(now, src, &ticket, sid, REJECT_FULL);
            return true;
        }
        if let Some(old) = live {
            self.spect_drop(now, old, SDrop::Replaced);
        }
        let mut link = Link::new(self.cfg.link.clone(), sid, keys.s2c, keys.c2s);
        if link.receive(now, h, data).is_err() {
            return true;
        }
        let mut ch = [0u8; 8];
        self.spect.fill(&mut ch);
        let mut w = spect_welcome(if self.cast_ticket(&tid) { 0 } else { spect }, mode::DEDICATED, (self.cfg.t_drop_us / 1000) as u32); // 3.7 P-LANCAST: a cast source's WELCOME names index 0 (the decoders take 0..7) // REJOIN-LAN: the spectator lane's WELCOME names the dedicated lane on a LAN relay too (the decoders require it)
        w.server_flags |= self.seed_welcome_flags(&hello.ticket_id); // 3.6 DURUM-ROLE
        let s = SpectSession {
            id: sid,
            addr: src,
            link,
            path: PathState {
                validated: false,
                challenge: Some(ch),
                sent_us: now,
                tries: 1,
                bytes_in: data.len() as u64,
                bytes_out: 0,
                prev_addr: None,
            },
            room: room_id,
            spect,
            ticket_id: hello.ticket_id,
            state: SState::Bound,
            backlog: VecDeque::new(),
            backlog_bytes: 0,
            req_side: BTreeMap::new(),
            items: vec![control(&Record::Welcome(w)), control(&Record::PathChallenge(ch))],
            bucket: (0.0, 0),
            rejoin,
            rejoin_from: None,
            rtt_due: 0,
        };
        self.spect.sessions.insert(sid, s);
        if let Some(t) = self.spect.tickets.get_mut(&hello.ticket_id) {
            t.live = Some(sid);
            t.last_hello_ms = hello.client_time_ms;
        }
        self.spect.counters.hello_ok += 1;
        self.seed_session(now, sid, &hello.ticket_id); // 3.6 DURUM-ROLE
        if cast {
            self.cast_bound(sid, room_id); // 3.7 P-LANCAST
        }
        self.log(|| format!("spectator {:016x} room {} index {} bound", sid, room_id, spect));
        self.events.push(RelayEvent::SpectState { room: room_id, spect, state: "bound" });
        true
    }

    /// A member-format HELLO (flags 0) on a spectator ticket: dropped, counted.
    pub(super) fn spect_flagless(&mut self, ticket_id: &[u8; 16]) -> bool {
        if self.spect.tickets.contains_key(ticket_id) {
            self.spect.counters.hello_flag_mismatch += 1;
            return true;
        }
        false
    }

    fn spect_note_source(&mut self, sid: u64, src: SocketAddr, newest: bool, len: usize) {
        let Some(s) = self.spect.sessions.get_mut(&sid) else { return };
        if src != s.addr {
            if newest && !s.path.validated && s.path.prev_addr == Some(src) {
                s.addr = src;
                s.path.validated = true;
                s.path.challenge = None;
                s.path.prev_addr = None;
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
            }
        }
        if !s.path.validated && src == s.addr {
            s.path.bytes_in += len as u64;
        }
    }

    // ------------------------------------------------------------ datagrams

    /// An authenticated-looking DATA datagram of spectator session `sid`.
    pub(super) fn spect_datagram(&mut self, now: u64, src: SocketAddr, h: &Header, data: &[u8]) {
        self.spect.counters.rx_dgrams += 1;
        let sid = h.session_id;
        let info = {
            let Some(s) = self.spect.sessions.get_mut(&sid) else { return };
            if !s.link.precheck(h.seq) {
                return;
            }
            match s.link.receive(now, h, data) {
                Ok(i) => i,
                Err(_) => return,
            }
        };
        self.spect_note_source(sid, src, info.newest, data.len());
        let frames = match parse_uplink(payload_of(&info.plain)) {
            Ok(f) => f,
            Err(_) => {
                self.spect_drop(now, sid, SDrop::Protocol);
                return;
            }
        };
        for f in frames {
            let Some(s) = self.spect.sessions.get_mut(&sid) else { return };
            match (f.rseq, f.rec) {
                (Some(rs), rec) => {
                    let before = s.link.r_in_next();
                    // 3.6 DURUM-ROLE: SPEC_SEED only from a session whose ticket has a seed role, and only its role's records
                    if let Up::Seed(x) = &rec {
                        if !self.seed_allowed(sid, x) {
                            self.spect_drop(now, sid, SDrop::Protocol);
                            return;
                        }
                    }
                    // 3.7 P-LANCAST: cast records only from a cast source's session, and a cast source never asks (SPEC_REQ)
                    let (is_cast, src_sess) = (matches!(rec, Up::Cast(_)), self.cast_session(sid));
                    if (is_cast && !src_sess) || (src_sess && matches!(rec, Up::Req(_) | Up::RejoinReady(_) | Up::TakeReady(_) | Up::Seed(_))) {
                        self.spect_drop(now, sid, SDrop::Protocol);
                        return;
                    }
                    let Some(s) = self.spect.sessions.get_mut(&sid) else { return };
                    if matches!(rec, Up::Req(_) | Up::RejoinReady(_) | Up::TakeReady(_) | Up::Seed(_) | Up::Cast(_)) {
                        // REJOIN-1: REJOIN_READY only from a returning station's session (anyone else: the protocol
                        // error it always was)
                        if matches!(rec, Up::RejoinReady(_)) && s.rejoin.is_none() {
                            self.spect_drop(now, sid, SDrop::Protocol);
                            return;
                        }
                        // BOT-1: TAKE_READY only from a newcomer's session
                        if matches!(rec, Up::TakeReady(_)) && s.rejoin != Some(TAKE_AID) {
                            self.spect_drop(now, sid, SDrop::Protocol);
                            return;
                        }
                        if rs >= before && rs - before < s.link.cfg.r_window && !s.req_side.contains_key(&rs) {
                            s.req_side.insert(rs, rec.clone());
                        }
                    }
                    let _ = s.link.recv_r(now, rs, Record::Nop);
                    let after = s.link.r_in_next();
                    let mut reqs = Vec::new();
                    for q in before..after {
                        if let Some(r) = s.req_side.remove(&q) {
                            reqs.push(r);
                        }
                    }
                    let nxt = s.link.r_in_next();
                    s.req_side.retain(|k, _| *k >= nxt);
                    for q in reqs {
                        match q {
                            Up::Req(q) => self.spect_req(now, sid, q),
                            Up::RejoinReady(r) => self.spect_rejoin_ready(sid, r),
                            Up::TakeReady(t) => self.spect_take_ready(now, sid, t),
                            Up::Seed(x) => {
                                // 3.6 SEED-KUYRUK (H-304): a second stray READY is a protocol error
                                if !self.seed_rx(now, sid, x) {
                                    self.spect_drop(now, sid, SDrop::Protocol);
                                    return;
                                }
                            }
                            Up::Cast(x) => {
                                // 3.7 P-LANCAST: into the cast room's store
                                if !self.cast_rx(now, sid, x) {
                                    self.spect_drop(now, sid, SDrop::Protocol);
                                    return;
                                }
                            }
                            _ => {}
                        }
                    }
                }
                (None, Up::Bye(_)) => {
                    self.spect_drop(now, sid, SDrop::Left);
                    return;
                }
                // REJOIN-1: a returning station's keys (U lane); anyone else: the protocol error it always was
                (None, Up::RejoinKeys(k)) => {
                    if s.rejoin.is_none() {
                        self.spect_drop(now, sid, SDrop::Protocol);
                        return;
                    }
                    let room = s.room;
                    self.spect_rejoin_keys(sid, room, k);
                }
                (None, Up::Echo(e)) => {
                    if !e.reply {
                        s.items.push(OutItem {
                            bytes: encode_framed(None, &Record::Echo(Echo { nonce: e.nonce, reply: true })),
                            prio: prio::U,
                            key: 0,
                            origin_us: 0,
                        });
                    }
                }
                (None, Up::PathResponse(x)) => {
                    if s.path.challenge == Some(x) && !s.path.validated {
                        s.path.validated = true;
                        s.path.challenge = None;
                        s.path.prev_addr = None;
                        self.spect.counters.path_validated += 1;
                    }
                }
                (None, _) => {}
            }
        }
    }

    /// REJOIN-1: REJOIN_READY of returning station `sid` (in R order): its seat takes its keys from the first set it
    /// asked for or the first set whose statue record is not built yet, whichever is later (the relay is the only
    /// composer, so every station sees the seat start carrying keys in that same set S without being told; I4). The
    /// answer goes to this session only: SPEC_EVENT REJOIN_LIVE {aid, n = S}, or REJOIN_REFUSED {reason}.
    fn spect_rejoin_ready(&mut self, sid: u64, q: RejoinReady) {
        self.spect.counters.rejoin_ready += 1;
        let Some((room_id, aid)) = self.spect.sessions.get(&sid).and_then(|s| s.rejoin.map(|a| (s.room, a))) else { return };
        let mut seq_res: Result<u64, u8> = Err(rejoin_refused::NO_SESSION);
        let mut epoch = q.ds_epoch;
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            if ds.epoch == q.ds_epoch {
                epoch = ds.epoch;
                seq_res = match ds.seq.rejoin_start(aid, sid, q.n as u64) {
                    Ok(from) => Ok(from),
                    Err(dsseq::SeqError::AlreadyMember) => Err(rejoin_refused::TAKEN),
                    Err(dsseq::SeqError::Halted) => Err(rejoin_refused::NO_SESSION),
                    Err(_) => Err(rejoin_refused::NOT_STATUE),
                };
            }
        }
        let (kind, reason, n) = match seq_res {
            Ok(from) => {
                self.spect.counters.rejoin_live += 1;
                if let Some(s) = self.spect.sessions.get_mut(&sid) {
                    s.rejoin_from = Some(from);
                    // 3.7 N-DONUS (H-424): the lobby shows the seat connected again (its member state stays "gone")
                    self.events.push(RelayEvent::SpectState { room: room_id, spect: s.spect, state: crate::spect_wire::LIVE_STATE });
                }
                eprintln!("[relay] room {} REJOIN: seat aid {} driven by returning session {:016x} from set {} (asked {})", room_id, aid, sid, from, q.n);
                (ev::REJOIN_LIVE, 0, from.min(u32::MAX as u64) as u32)
            }
            Err(r) => {
                self.spect.counters.rejoin_refused += 1;
                eprintln!("[relay] room {} REJOIN: seat aid {} refused for session {:016x} (reason {})", room_id, aid, sid, r);
                (ev::REJOIN_REFUSED, r, q.n)
            }
        };
        let body = SpectRecord::Event(SpecEvent { ds_epoch: epoch, n, kind, aid, reason, arg: 0 }).encode_body();
        if let Some(s) = self.spect.sessions.get_mut(&sid) {
            s.backlog_bytes += body.len();
            s.backlog.push_back((srt::SPEC_EVENT, body));
        }
    }

    /// BOT-1 (`docs/v35/BOT-1.md`): TAKE_READY of newcomer `sid` (in R order): the lowest computer player's seat of its
    /// mask that is not a member joins the session as a statue driven by its keys from set S on, its records marked until
    /// the parent's flag2 names the seat ([`dsseq::Sequencer::take_seat`]). The members are not told (no association, no
    /// spectator JOIN / K1 event: no station's layer A ever sees this aid); the game ignores the aid's records until the
    /// round boundary where every station makes the seat a human one from the stream. The answer goes to this session
    /// only: REJOIN_LIVE {aid, n = S}, or REJOIN_REFUSED {reason} (NO_SEAT, HOST_GONE, TAKEN, NO_SESSION).
    fn spect_take_ready(&mut self, now: u64, sid: u64, q: TakeReady) {
        self.spect.counters.take_ready += 1;
        let Some(room_id) = self.spect.sessions.get(&sid).map(|s| s.room) else { return };
        let mut res: Result<(u8, u64), u8> = Err(rejoin_refused::NO_SESSION);
        let mut epoch = q.ds_epoch;
        let mut unblocked = 0usize;
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            if ds.epoch == q.ds_epoch {
                epoch = ds.epoch;
                res = if ds.seq.host_statue_flag2().is_some() {
                    Err(rejoin_refused::HOST_GONE)
                } else {
                    // GEC-1: an empty seat first (owner, 24 Nov), else a computer player's; the first try changes nothing
                    // when it is refused (NotInBitmap: none of those seats is free)
                    let first = if q.free_mask != 0 { ds.seq.take_seat(q.free_mask, sid, q.n as u64) } else { Err(dsseq::SeqError::NotInBitmap) };
                    let tried = match first {
                        Err(dsseq::SeqError::NotInBitmap) => ds.seq.take_seat(q.com_mask, sid, q.n as u64),
                        r => r,
                    };
                    match tried {
                        Ok((aid, from, sets)) => {
                            for set in &sets {
                                super::push_ring(ds, set, now);
                            }
                            unblocked = sets.len();
                            Ok((aid, from))
                        }
                        Err(dsseq::SeqError::Halted) => Err(rejoin_refused::NO_SESSION),
                        Err(dsseq::SeqError::AlreadyMember) => Err(rejoin_refused::TAKEN),
                        Err(dsseq::SeqError::NotInBitmap) => Err(rejoin_refused::NO_SEAT),
                        Err(_) => Err(rejoin_refused::NOT_STATUE),
                    }
                };
            }
        }
        if unblocked > 0 {
            self.counters.ds_sets_composed += unblocked as u64;
            for x in self.rooms[&room_id].sessions() {
                if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                    sd.scan_needed = true;
                }
            }
        }
        let (kind, aid, reason, n) = match res {
            Ok((aid, from)) => {
                self.spect.counters.take_live += 1;
                if let Some(s) = self.spect.sessions.get_mut(&sid) {
                    s.rejoin_from = Some(from);
                }
                // GEC-1: "empty seat" when the seat came from free_mask; the line of BOT-1 byte for byte otherwise
                let what = if q.free_mask & (1u8 << (aid & 7)) != 0 { "empty" } else { "computer" };
                eprintln!(
                    "[relay] room {} TAKEOVER: {} seat aid {} driven by newcomer session {:016x} from set {} (asked {}, mask {:02X}{})",
                    room_id, what, aid, sid, from, q.n, q.com_mask, free_note(q.free_mask)
                );
                (ev::REJOIN_LIVE, aid, 0, from.min(u32::MAX as u64) as u32)
            }
            Err(r) => {
                self.spect.counters.take_refused += 1;
                eprintln!(
                    "[relay] room {} TAKEOVER: refused for session {:016x} (reason {}, mask {:02X}{})",
                    room_id, sid, r, q.com_mask, free_note(q.free_mask)
                );
                (ev::REJOIN_REFUSED, ev::NO_AID, r, q.n)
            }
        };
        let body = SpectRecord::Event(SpecEvent { ds_epoch: epoch, n, kind, aid, reason, arg: 0 }).encode_body();
        if let Some(s) = self.spect.sessions.get_mut(&sid) {
            s.backlog_bytes += body.len();
            s.backlog.push_back((srt::SPEC_EVENT, body));
        }
    }

    /// BOT-1: the newcomers' seats the parent's flag2 names since the last call (the takeover is done in the stream):
    /// one `SpectState "takenN"` each, for the lobby's seat list.
    pub(super) fn take_done_events(&mut self, room_id: u32) {
        if !self.cfg.takeover {
            return;
        }
        let Some(done) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()).map(|ds| ds.seq.take_done()) else { return };
        for (aid, owner) in done {
            self.spect.counters.take_done += 1;
            let spect = self.spect.sessions.get(&owner).map(|s| s.spect);
            eprintln!("[relay] room {} TAKEOVER: seat aid {} is a human seat now (newcomer session {:016x})", room_id, aid, owner);
            if let Some(spect) = spect {
                self.events.push(RelayEvent::SpectState { room: room_id, spect, state: TAKEN_STATE[(aid & 7) as usize] });
            }
        }
    }

    /// REJOIN-1: REJOIN_KEYS of returning station `sid`: each set's keys go to its seat's drive while that set's statue
    /// record is not built yet (late keys are dropped: the stream never waits for the returning station).
    fn spect_rejoin_keys(&mut self, sid: u64, room_id: u32, k: RejoinKeys) {
        let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) else { return };
        // 3.7 M-DONUS (RJ-TOUCH): the run's touch (spect_wire::REJOIN_TOUCH_TAG)
        if k.ds_epoch & crate::spect_wire::REJOIN_TOUCH_TAG != 0 && ds.epoch & crate::spect_wire::REJOIN_TOUCH_TAG == 0 {
            if k.ds_epoch & !crate::spect_wire::REJOIN_TOUCH_TAG == ds.epoch {
                for (i, t) in k.keys.iter().enumerate() {
                    ds.seq.rejoin_touch(sid, k.first_n as u64 + i as u64, *t);
                }
            }
            return;
        }
        if ds.epoch != k.ds_epoch {
            return;
        }
        let mut took = 0;
        for (i, key) in k.keys.iter().enumerate() {
            if ds.seq.rejoin_keys(sid, k.first_n as u64 + i as u64, *key) {
                took += 1;
            }
        }
        self.spect.counters.rejoin_keys_rx += k.keys.len() as u64;
        self.spect.counters.rejoin_keys_taken += took;
    }

    /// SPEC_REQ (§8.2: a new request restarts the machine from BOUND).
    fn spect_req(&mut self, now: u64, sid: u64, q: SpecReq) {
        self.spect.counters.requests += 1;
        let Some(s) = self.spect.sessions.get_mut(&sid) else { return };
        if matches!(s.state, SState::Closing { .. }) {
            return;
        }
        // records of an earlier request that never entered the link
        s.backlog.clear();
        s.backlog_bytes = 0;
        let room_id = s.room;
        let Some(r) = self.spect.rooms.get(&room_id) else { return };
        let next_serial = r.next_serial;
        if q.flags & req_flags::NEXT_SESSION != 0 {
            if let Some(s) = self.spect.sessions.get_mut(&sid) {
                s.state = SState::Wait { min: next_serial };
            }
            self.spect_gc(room_id);
            return;
        }
        // resume: the chunk that holds resume_n of a stored session
        if q.resume_epoch != 0 {
            let hit = r.sessions.iter().rev().find(|st| st.open.ds_epoch == q.resume_epoch).and_then(|st| {
                let c = q.resume_n / CHUNK_SETS;
                st.chunk_index(c).map(|i| (st.serial, i, c * CHUNK_SETS))
            });
            if let Some((serial, idx, first_n)) = hit {
                self.spect.counters.resumes += 1;
                self.spect_start(now, sid, serial, idx, first_n);
                self.spect_gc(room_id);
                return;
            }
        }
        let state = match r.open {
            Some(serial) => {
                let base = r.store(serial).map_or(1, |st| st.base);
                if base == 0 {
                    self.spect_start(now, sid, serial, 0, 0);
                    None
                } else {
                    let epoch = r.store(serial).map_or(0, |st| st.open.ds_epoch);
                    let n = r.store(serial).map_or(0, |st| st.live_n());
                    self.spect_no_history(sid, epoch, n);
                    Some(SState::Wait { min: serial + 1 })
                }
            }
            None => Some(SState::Wait { min: next_serial }),
        };
        if let (Some(st), Some(s)) = (state, self.spect.sessions.get_mut(&sid)) {
            s.state = st;
        }
        self.spect_gc(room_id);
    }

    fn spect_no_history(&mut self, sid: u64, epoch: u32, n: u32) {
        self.spect.counters.no_history += 1;
        let body = SpectRecord::Event(SpecEvent { ds_epoch: epoch, n, kind: ev::NO_HISTORY, aid: ev::NO_AID, reason: 0, arg: 0 }).encode_body();
        if let Some(s) = self.spect.sessions.get_mut(&sid) {
            s.backlog_bytes += body.len();
            s.backlog.push_back((srt::SPEC_EVENT, body));
        }
    }

    /// Start streaming session `serial` at item `idx` (SPEC_OPEN first; on a
    /// resume the newest association table and the setup blocks before it).
    fn spect_start(&mut self, _now: u64, sid: u64, serial: u32, idx: usize, first_n: u32) {
        let Relay { spect, .. } = self;
        let Some(s) = spect.sessions.get_mut(&sid) else { return };
        let Some(st) = spect.rooms.get(&s.room).and_then(|r| r.store(serial)) else { return };
        let mut open = st.open.clone();
        open.first_n = first_n;
        open.spec_flags = if first_n > 0 { open_flags::RESUME } else { 0 };
        open.live_n = st.live_n().max(first_n.saturating_sub(1));
        let mut recs: Vec<(u8, Vec<u8>)> = vec![(srt::SPEC_OPEN, SpectRecord::Open(open).encode_body())];
        if idx > 0 {
            if let Some((_, a)) = st.assocs.iter().rev().find(|(i, _)| *i < idx) {
                recs.push((srt::SPEC_ASSOC, SpectRecord::Assoc(a.clone()).encode_body()));
            }
            for (i, at_n, block) in &st.setups {
                if *i < idx {
                    let rec = SpectRecord::Setup(SpecSetup { ds_epoch: st.open.ds_epoch, at_n: *at_n, block: block.clone() });
                    recs.push((srt::SPEC_SETUP, rec.encode_body()));
                }
            }
        }
        for (t, mut b) in recs {
            b.shrink_to_fit(); // SEY-6: the queue cap counts len (see below)
            s.backlog_bytes += b.len();
            s.backlog.push_back((t, b));
        }
        s.state = SState::Stream { serial, next: idx, live: false };
        spect.counters.opens_sent += 1;
    }

    /// End spectator session `sid` (BYE unless it left).
    fn spect_drop(&mut self, now: u64, sid: u64, why: SDrop) {
        let Some(mut s) = self.spect.sessions.remove(&sid) else { return };
        self.seed_session_gone(sid); // 3.6 DURUM-ROLE
        self.cast_gone(sid); // 3.7 P-LANCAST
        let c = &mut self.spect.counters;
        let bye = match why {
            SDrop::Left => {
                c.drop_left += 1;
                None
            }
            SDrop::Timeout => {
                c.drop_timeout += 1;
                Some(bye_reason::TIMEOUT)
            }
            SDrop::Protocol => {
                c.drop_protocol += 1;
                Some(bye_reason::PROTOCOL)
            }
            SDrop::QueueCap => {
                c.drop_queue_cap += 1;
                Some(bye_reason::QUEUE_CAP)
            }
            SDrop::Replaced => {
                c.drop_replaced += 1;
                Some(bye_reason::REPLACED)
            }
            SDrop::RoomClosed => {
                c.drop_room_closed += 1;
                Some(bye_reason::ROOM_CLOSED)
            }
            SDrop::Removed => {
                c.drop_removed += 1;
                Some(bye_reason::QUIT)
            }
        };
        if let Some(reason) = bye {
            // one datagram with only the BYE, outside the frame budget (a
            // spectator dropped for its backlog has spent it)
            let d = s.link.build_raw(now, &encode_framed(None, &Record::Bye(Bye { reason })));
            s.link.note_sent(now, d.len());
            self.spect.counters.tx_dgrams += 1;
            self.spect.counters.tx_bytes += d.len() as u64;
            self.out.push(super::Outgoing { dst: s.addr, bytes: d, origin_us: 0 });
        }
        if let Some(t) = self.spect.tickets.get_mut(&s.ticket_id) {
            if t.live == Some(sid) {
                t.live = None;
            }
            t.retired.push_back(sid);
            if t.retired.len() > 32 {
                t.retired.pop_front();
            }
        }
        // REJOIN-1: a returning station's drive stops with its session (its seat is a statue again from the next record)
        if s.rejoin.is_some() {
            if let Some(tot) = self.rooms.get_mut(&s.room).and_then(|r| r.ds.as_mut()).and_then(|ds| ds.seq.rejoin_stop(sid)) {
                self.spect.counters.rejoin_stops += 1;
                eprintln!(
                    "[relay] room {} REJOIN stop ({:?}): {}",
                    s.room,
                    why,
                    serde_json::to_string(&tot).unwrap_or_default()
                );
            }
        }
        self.log(|| format!("spectator {:016x} room {} dropped ({:?})", sid, s.room, why));
        self.events.push(RelayEvent::SpectState { room: s.room, spect: s.spect, state: "gone" });
        let room = s.room;
        self.spect_gc(room);
    }

    // ------------------------------------------------------------ timers

    /// `poll`: batches that reached 100 ms, link timers, liveness, path
    /// validation retries.
    pub(super) fn spect_poll(&mut self, now: u64) {
        if !self.cfg.spectate {
            return;
        }
        let mut rooms: Vec<u32> = self.spect.rooms.keys().copied().collect();
        rooms.sort_unstable();
        for rid in rooms {
            self.spect_drain(rid);
            let Relay { spect, .. } = self;
            let Some(r) = spect.rooms.get_mut(&rid) else { continue };
            let Some(st) = r.open_store_mut() else { continue };
            if st.batch.as_ref().map_or(false, |b| now >= b.started_us + BATCH_US) {
                let b = st.close_batch(&mut spect.counters);
                r.bytes += b;
                spect.store_bytes += b;
                self.spect_bound(rid);
            }
        }
        self.seed_poll(now); // 3.6 DURUM-ROLE
        let mut ids: Vec<u64> = self.spect.sessions.keys().copied().collect();
        ids.sort_unstable();
        for sid in ids {
            let (t_drop, retry, tries_max) = (self.cfg.t_drop_us, self.cfg.path_retry_us, self.cfg.path_max_tries);
            let mut ch = [0u8; 8];
            let retry_due = self.spect.sessions.get(&sid).map_or(false, |s| {
                !s.path.validated && now >= s.path.sent_us + retry && s.path.tries < tries_max
            });
            if retry_due {
                self.spect.fill(&mut ch);
            }
            let Some(s) = self.spect.sessions.get_mut(&sid) else { continue };
            if s.link.next_deadline(now).map_or(false, |t| t <= now) {
                s.link.on_timers(now);
            }
            if now.saturating_sub(s.link.last_rx_us) > t_drop && !matches!(s.state, SState::Closing { .. }) {
                self.spect_drop(now, sid, SDrop::Timeout);
                continue;
            }
            // 3.6 A-YERINE-GEC (H-120): a driving session's round trip for the lobby, at the members' stats period
            if s.rejoin.is_some() {
                if s.rtt_due == 0 {
                    s.rtt_due = now + self.cfg.stats_push_us;
                } else if now >= s.rtt_due {
                    s.rtt_due = now + self.cfg.stats_push_us;
                    // 3.7 X-ARAC H-251: 0 reads as "no sample" in the lobby, so a round trip of 1..999 us is sent as 1 ms
                    let us = s.link.rtt.srtt_us();
                    let (room, spect, rtt_ms) = (s.room, s.spect, (us / 1000).max(us.min(1)).min(u32::MAX as u64) as u32);
                    self.events.push(RelayEvent::SpectRtt { room, spect, rtt_ms });
                }
            }
            if !s.path.validated && now >= s.path.sent_us + retry {
                if s.path.tries < tries_max {
                    s.path.challenge = Some(ch);
                    s.path.sent_us = now;
                    s.path.tries += 1;
                    s.items.push(control(&Record::PathChallenge(ch)));
                } else if let Some(prev) = s.path.prev_addr.take() {
                    s.addr = prev;
                    s.path.validated = true;
                    s.path.challenge = None;
                } else {
                    s.path.sent_us = now;
                    s.path.tries = 0;
                }
            }
        }
    }

    // ------------------------------------------------------------ fan-out

    /// `flush`, after the members' datagrams: each spectator's records and
    /// datagrams.
    pub(super) fn spect_flush(&mut self, now: u64) {
        if !self.cfg.spectate {
            return;
        }
        let mut rooms: Vec<u32> = self.spect.rooms.keys().copied().collect();
        rooms.sort_unstable();
        for rid in &rooms {
            self.spect_drain(*rid);
        }
        let mut ids: Vec<u64> = self.spect.sessions.keys().copied().collect();
        ids.sort_unstable();
        for sid in ids {
            self.spect_flush_one(now, sid);
        }
        for rid in rooms {
            self.spect_gc(rid);
        }
    }

    fn spect_flush_one(&mut self, now: u64, sid: u64) {
        // Closing: BYE once ROOM_END is acked (or at the deadline)
        if let Some(SState::Closing { until }) = self.spect.sessions.get(&sid).map(|s| s.state) {
            let done = self.spect.sessions.get(&sid).map_or(true, |s| s.backlog.is_empty() && s.link.r_outstanding() == 0);
            if done || now >= until {
                self.spect_drop(now, sid, SDrop::RoomClosed);
                return;
            }
        }
        // the bound: a spectator that does not ack (3.6 SEED-KUYRUK, H-304: its queued seed STATUS records count, and a
        // full seed queue is the same overflow)
        let (seed_q, seed_over) = self.seed_queued(sid);
        let inflight = self.spect.sessions.get(&sid).map_or(0, |s| s.backlog_bytes + s.link.r_unacked_bytes()) + seed_q;
        if inflight > SPECT_QUEUE_CAP || seed_over {
            self.spect_drop(now, sid, SDrop::QueueCap);
            return;
        }
        self.spect_fill(now, sid);
        self.seed_pump(now, sid); // 3.6 DURUM-ROLE
        let Relay { spect, out, .. } = self;
        let Some(s) = spect.sessions.get_mut(&sid) else { return };
        while let Some((t, b)) = s.backlog.front() {
            if s.link.queue_r_raw(*t, b, 0, now).is_err() {
                break;
            }
            s.backlog_bytes -= b.len();
            s.backlog.pop_front();
        }
        let items = std::mem::take(&mut s.items);
        if items.is_empty() && !s.link.wants_flush(now) {
            return;
        }
        let cap = if s.path.validated {
            None
        } else {
            Some(s.path.bytes_in.saturating_mul(3).saturating_sub(s.path.bytes_out) as usize)
        };
        let mut keep: Vec<(u64, OutItem)> = Vec::new();
        let mut items = items;
        for (i, it) in items.iter_mut().enumerate() {
            it.key = (1 << 40) | i as u64;
            keep.push((it.key, it.clone()));
        }
        let res = s.link.build(now, items, false, cap);
        for (k, mut it) in keep {
            if res.unsent_keys.contains(&k) && s.items.len() < 16 {
                it.key = 0;
                s.items.push(it);
            }
        }
        for d in res.datagrams {
            if !s.path.validated {
                s.path.bytes_out += d.bytes.len() as u64;
            }
            spect.counters.tx_dgrams += 1;
            spect.counters.tx_bytes += d.bytes.len() as u64;
            out.push(super::Outgoing { dst: s.addr, bytes: d.bytes, origin_us: 0 });
        }
    }

    /// Queue what the cursor of `sid` may queue now (§5.5).
    fn spect_fill(&mut self, now: u64, sid: u64) {
        for _ in 0..4096 {
            let Some(s) = self.spect.sessions.get(&sid) else { return };
            let room_id = s.room;
            match s.state {
                SState::Bound | SState::Closing { .. } => return,
                SState::Wait { min } => {
                    let open = self.spect.rooms.get(&room_id).and_then(|r| r.open.map(|o| (o, r.store(o).map_or(1, |st| st.base))));
                    match open {
                        Some((serial, 0)) if serial >= min => self.spect_start(now, sid, serial, 0, 0),
                        Some((serial, _)) if serial >= min => {
                            let (e, n) = self
                                .spect
                                .rooms
                                .get(&room_id)
                                .and_then(|r| r.store(serial))
                                .map_or((0, 0), |st| (st.open.ds_epoch, st.live_n()));
                            self.spect_no_history(sid, e, n);
                            if let Some(s) = self.spect.sessions.get_mut(&sid) {
                                s.state = SState::Wait { min: serial + 1 };
                            }
                        }
                        _ => return,
                    }
                }
                SState::Stream { serial, next, live } => {
                    let inflight = s.backlog_bytes + s.link.r_unacked_bytes();
                    let Relay { spect, .. } = self;
                    let Some(st) = spect.rooms.get(&room_id).and_then(|r| r.store(serial)) else {
                        // the session is gone (room store pruned it): next one
                        if let Some(s) = spect.sessions.get_mut(&sid) {
                            s.state = SState::Wait { min: serial + 1 };
                        }
                        continue;
                    };
                    if next < st.base {
                        let (e, n) = (st.open.ds_epoch, st.live_n());
                        if let Some(s) = spect.sessions.get_mut(&sid) {
                            s.state = SState::Wait { min: serial + 1 };
                        }
                        self.spect_no_history(sid, e, n);
                        continue;
                    }
                    if next >= st.end() {
                        let closed = st.closed;
                        if let Some(s) = spect.sessions.get_mut(&sid) {
                            s.state = if closed { SState::Wait { min: serial + 1 } } else { SState::Stream { serial, next, live: true } };
                        }
                        if closed {
                            continue;
                        }
                        return;
                    }
                    if !live && inflight >= SPECT_INFLIGHT_MAX {
                        return;
                    }
                    let live_n = st.live_n();
                    let (rtype, body, k, sets) = build_record(st, next, live, live_n);
                    if !live {
                        if !take_bytes(&mut spect.relay_bucket, now, CATCHUP_BYTES_PER_S_RELAY, body.len()) {
                            return;
                        }
                        let s = spect.sessions.get_mut(&sid).unwrap();
                        if !take_bytes(&mut s.bucket, now, CATCHUP_BYTES_PER_S, body.len()) {
                            refund(&mut spect.relay_bucket, body.len());
                            return;
                        }
                        spect.counters.catchup_records += 1;
                    } else {
                        spect.counters.live_records += 1;
                    }
                    if sets {
                        spect.counters.sets_records += 1;
                    }
                    spect.counters.record_bytes += body.len() as u64;
                    let s = spect.sessions.get_mut(&sid).unwrap();
                    // SEY-6: the queue cap counts len; an encoded body kept
                    // the writer's doubled capacity (a 1,076-byte record in
                    // a 2,048-byte block) and 512 KiB counted held ~1 MiB
                    let mut body = body;
                    body.shrink_to_fit();
                    s.backlog_bytes += body.len();
                    s.backlog.push_back((rtype, body));
                    s.state = SState::Stream { serial, next: next + k, live };
                }
            }
        }
    }
}

/// The record for item `next` (a SPEC_SETS coalesces consecutive batches of
/// one chunk up to SETS_DATA_MAX in catch-up; live = one batch): (type,
/// body, items used, is SPEC_SETS).
fn build_record(st: &SessStore, next: usize, live: bool, live_n: u32) -> (u8, Vec<u8>, usize, bool) {
    let epoch = st.open.ds_epoch;
    match &st.items[next - st.base] {
        Item::Batch { first_n, count, flags, t_us, data } => {
            let mut d = data.clone();
            let (mut cnt, mut fl, mut k) = (*count, *flags, 1usize);
            let chunk = first_n / CHUNK_SETS;
            while !live && fl & sets_flags::CHUNK_END == 0 {
                let Some(Item::Batch { first_n: f2, count: c2, flags: g2, data: d2, .. }) = st.items.get(next - st.base + k) else {
                    break;
                };
                if f2 / CHUNK_SETS != chunk || *f2 != first_n + cnt as u32 || d.len() + d2.len() > SETS_DATA_MAX {
                    break;
                }
                d.extend_from_slice(d2);
                cnt += c2;
                fl |= g2 & sets_flags::CHUNK_END;
                k += 1;
            }
            let live_n = live_n.max(first_n + cnt as u32 - 1);
            let rec = SpecSets { ds_epoch: epoch, first_n: *first_n, count: cnt, flags: fl, codec: st.open.codec, t_us: *t_us, live_n, data: d };
            (srt::SPEC_SETS, SpectRecord::Sets(rec).encode_body(), k, true)
        }
        Item::Setup { at_n, block } => {
            (srt::SPEC_SETUP, SpectRecord::Setup(SpecSetup { ds_epoch: epoch, at_n: *at_n, block: block.clone() }).encode_body(), 1, false)
        }
        Item::Assoc(a) => (srt::SPEC_ASSOC, SpectRecord::Assoc(a.clone()).encode_body(), 1, false),
        Item::Event(e) => (srt::SPEC_EVENT, SpectRecord::Event(e.clone()).encode_body(), 1, false),
    }
}

fn control(rec: &Record) -> OutItem {
    OutItem { bytes: encode_framed(None, rec), prio: prio::CONTROL, key: 0, origin_us: 0 }
}

/// GEC-1: the empty seats of a TAKE_READY in the relay's log line (nothing when there is none: BOT-1's line).
fn free_note(free: u8) -> String {
    if free == 0 {
        String::new()
    } else {
        format!(", free {:02X}", free)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn setup_round(block: &[u8]) -> Vec<u8> {
        // one port-14 sub-packet: 8-byte header + block, seq flag (+2), dest flag (+2)
        let len = 8 + block.len();
        let hdr: u16 = 0x8000 | 0x1000 | 0x0800 | (14 << 8) | (len / 2) as u16;
        let mut f = hdr.to_le_bytes().to_vec();
        f.extend_from_slice(&1u16.to_le_bytes());
        f.extend_from_slice(&3u16.to_le_bytes());
        f.extend_from_slice(&(SETUP_BYTES as u32).to_le_bytes());
        f.extend_from_slice(block);
        f.extend_from_slice(&7u16.to_le_bytes());
        f.extend_from_slice(&0x00FEu16.to_le_bytes());
        f
    }

    /// Ported from `w9/sey2` spectap (its unit test).
    #[test]
    fn setup_block_is_found() {
        let block: Vec<u8> = (0..SETUP_BYTES).map(|i| (i * 7) as u8).collect();
        let f = setup_round(&block);
        assert_eq!(find_setup_block(&f).as_deref(), Some(&block[..]));
        let mut g = f.clone();
        g[2] = 0;
        assert!(find_setup_block(&g).is_none(), "a type-0 control packet is not a block");
        assert!(find_setup_block(&[0x04, 0x81, 0, 0, 0, 0, 0, 0, 0, 0]).is_none());
        assert!(find_setup_block(&f[..f.len() - 10]).is_none(), "a truncated frame");
    }

    #[test]
    fn mb_pieces_from_a_reply_frame() {
        // vstation reply_frame: 0x8104 (port 1, 4 halfwords) + the 8-byte MB message
        let mut f = 0x8104u16.to_le_bytes().to_vec();
        f.extend_from_slice(&[7, 2, 1, 2, 3, 4, 5, 6]);
        assert_eq!(find_mb_piece(&f), Some((2, [1, 2, 3, 4, 5, 6])));
        f[2] = 8;
        assert_eq!(find_mb_piece(&f), None);
        assert_eq!(find_mb_piece(&[0x04]), None);
    }

    #[test]
    fn store_batches_by_chunk_and_soft_max() {
        let mut c = SpectCounters::default();
        let mut st = SessStore {
            serial: 1,
            open: SpecOpen {
                ds_epoch: 3, bss_epoch: 2, port: 15, l: 2, aid_bitmap: 0xFF, data_len: 32, ds_flags: 0, host_engine: 0,
                spec_flags: 0, codec: 0, first_n: 0, live_n: 0,
            },
            open_us: 1000,
            newest: None,
            closed: false,
            broken: false,
            items: VecDeque::new(),
            base: 0,
            enc: crate::spect_codec::verbatim_encoder(),
            batch: None,
            chunk: None,
            fresh_chunk: false,
            setups: Vec::new(),
            assocs: Vec::new(),
            events: 0,
            bytes: 0,
        };
        let data = vec![0u8; 8 * 32];
        for n in 0..1300u32 {
            st.add_set(n, 0xFF, &data, 1000 + n as u64 * 16_715, &mut c);
        }
        st.close_batch(&mut c);
        // every batch: two sets (264 bytes each; two reach 448), whole chunks, flags at the edges
        let batches: Vec<(u32, u16, u8)> = st
            .items
            .iter()
            .filter_map(|i| match i {
                Item::Batch { first_n, count, flags, .. } => Some((*first_n, *count, *flags)),
                _ => None,
            })
            .collect();
        let total: u32 = batches.iter().map(|b| b.1 as u32).sum();
        assert_eq!(total, 1300);
        assert!(batches.iter().all(|b| b.0 % CHUNK_SETS + b.1 as u32 <= CHUNK_SETS));
        let starts: Vec<u32> = batches.iter().filter(|b| b.2 & sets_flags::CHUNK_START != 0).map(|b| b.0).collect();
        assert_eq!(starts, vec![0, 600, 1200]);
        let ends: Vec<u32> = batches.iter().filter(|b| b.2 & sets_flags::CHUNK_END != 0).map(|b| b.0 + b.1 as u32 - 1).collect();
        assert_eq!(ends, vec![599, 1199]);
        assert!(batches.iter().all(|b| b.1 == 2));
        assert_eq!(st.chunk_index(1), Some(300));
        // pruning one chunk keeps the rest addressable
        let before = st.items.len();
        let freed = st.prune_front();
        assert!(freed > 0);
        assert_eq!(st.base, 300);
        assert_eq!(st.items.len(), before - 300);
        assert_eq!(st.chunk_index(0), None);
        assert_eq!(st.chunk_index(1), Some(300));
    }
}

#[cfg(test)]
#[path = "relay_spect_mem.rs"]
mod mem_caps;

/// B5-1 (3.5): the session captures for the server's replay store (`crate::replay_store`).
#[path = "relay_b5.rs"]
mod b5;

/// 3.6 DURUM-ROLE: the round-start state transfer (`docs/v36/DURUM-ROLE.md`)
#[path = "relay_seed.rs"]
pub mod seed;

/// 3.7 P-LANCAST: a LAN room watched over the internet, the cast source's records into a memberless room's store
/// (`docs/v37/P-LANCAST.md`)
#[path = "relay_cast.rs"]
pub mod cast;
