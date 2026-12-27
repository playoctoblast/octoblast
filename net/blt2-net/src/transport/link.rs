//! One end of a B2W/2 session (relay side or runner side).
//!
//! R lane (PLAN §4.1): reliable and ordered per link.
//! - Every datagram carries `r_ack` (next expected rseq) and a 32-bit SACK.
//! - RTO = max(2*SRTT, 30 ms), doubled per consecutive timeout up to
//!   `rto_max_us` (deliberately below RFC 6298's 1 s floor).
//! - Tail-loss probe after 2*SRTT without ack progress (RFC 8985).
//! - RACK-style fast retransmit: a record is lost when a record sent later
//!   was acked, or when the peer echoes (t_echo) a datagram we sent later
//!   than the record's last transmission (+ reorder window) without acking
//!   it. This makes recovery after an outage immediate on the first
//!   datagram the peer gets through.
//! - Sparse records (association, parent state, DS_OPEN) are copied into
//!   the next 2 datagrams as well.
//! - At most `r_window` ([`R_WINDOW`] = 512) records / `r_bytes_cap`
//!   (512 KB) unacked per link; exceeding it is a protocol violation for
//!   the owner to handle. The receiver buffers out-of-order records up to
//!   the same window. The header SACK covers 32 records; while records more
//!   than 32 beyond `r_ack` are buffered, every DATA datagram starts with a
//!   SACK_EXT record covering the whole window, so the sender's view of
//!   what arrived is always exact (no spurious retransmission of records
//!   the peer already holds).
//!
//! Budget: at most `budget_per_frame` (4) datagrams per DS frame per
//! destination (token bucket); everything else is coalesced.

use std::collections::{BTreeMap, VecDeque};

use super::{ReplayWindow, RttEstimator};
use crate::proto::crypto::LaneKey;
use crate::proto::wire::*;
use crate::FRAME_US;

#[derive(Clone, Debug)]
pub struct LinkConfig {
    pub rto_min_us: u64,
    pub rto_max_us: u64,
    pub ack_delay_us: u64,
    pub frame_us: u64,
    pub budget_per_frame: u64,
    pub r_window: u32,
    pub r_bytes_cap: usize,
    pub sparse_repeats: u8,
    pub initial_rtt_us: u64,
}

impl Default for LinkConfig {
    fn default() -> Self {
        LinkConfig {
            rto_min_us: 30_000,
            rto_max_us: 250_000,
            ack_delay_us: 2_000,
            frame_us: FRAME_US,
            budget_per_frame: 4,
            r_window: R_WINDOW,
            r_bytes_cap: 512 * 1024,
            sparse_repeats: 2,
            initial_rtt_us: 100_000,
        }
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
pub struct LinkStats {
    pub dgrams_tx: u64,
    pub bytes_tx: u64,
    pub dgrams_rx: u64,
    pub bytes_rx: u64,
    pub bad_tag: u64,
    pub replayed: u64,
    pub ack_only_tx: u64,
    pub budget_deferred: u64,
    pub r_queued: u64,
    pub r_tx_first: u64,
    pub r_retx: u64,
    pub r_rto_events: u64,
    pub r_tlp: u64,
    pub r_rack_lost: u64,
    pub r_echo_lost: u64,
    pub r_rx: u64,
    pub r_rx_dup: u64,
    pub r_rx_buffered: u64,
    pub r_rx_out_of_window: u64,
    pub r_delivered: u64,
    pub rx_seq_first: u32,
    pub rx_seq_highest: u32,
    pub rx_accepted: u64,
}

impl LinkStats {
    /// Datagram loss observed by this receiver, parts per million.
    pub fn rx_loss_ppm(&self) -> u32 {
        if self.rx_accepted == 0 || self.rx_seq_highest < self.rx_seq_first {
            return 0;
        }
        let span = (self.rx_seq_highest - self.rx_seq_first) as u64 + 1;
        if span <= self.rx_accepted {
            return 0;
        }
        (((span - self.rx_accepted) * 1_000_000) / span) as u32
    }
}

/// Priorities for packing (lower first).
pub mod prio {
    pub const CONTROL: u8 = 0;
    pub const F: u8 = 10;
    pub const R_RETX: u8 = 20;
    pub const R_NEW: u8 = 30;
    pub const U: u8 = 50;
    /// Items at or above this priority only ride in datagrams that are
    /// being sent anyway (never cause an extra datagram).
    pub const REDUNDANT: u8 = 80;
    pub const SPARSE: u8 = 90;
}

/// A non-R framed record the owner wants in the next datagram(s).
#[derive(Clone, Debug)]
pub struct OutItem {
    pub bytes: Vec<u8>,
    pub prio: u8,
    /// Owner key reported back if the item did not fit the budget.
    pub key: u64,
    /// Receive time of the datagram that caused this record (for the
    /// relay's added-latency histogram); 0 = none.
    pub origin_us: u64,
}

#[derive(Clone, Debug)]
pub struct OutDatagram {
    pub bytes: Vec<u8>,
    /// Earliest origin among records sent for the first time; 0 = none.
    pub origin_us: u64,
}

#[derive(Clone, Debug, Default)]
pub struct BuildResult {
    pub datagrams: Vec<OutDatagram>,
    pub unsent_keys: Vec<u64>,
}

/// What `receive` learned from an authenticated datagram.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RecvInfo {
    /// Highest datagram seq seen so far (used for address migration).
    pub newest: bool,
    /// Local send time of the datagram the peer echoed (t_echo), if any.
    pub echo_sent_us: Option<u64>,
    /// SEC-3 (B2W/3): the datagram with its payload decrypted (same length
    /// and layout as the wire bytes: `payload_of(&plain)` gives the records).
    pub plain: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RecvError {
    Replay,
    BadTag,
}

#[derive(Debug)]
struct ROut {
    rseq: u32,
    bytes: Vec<u8>,
    rtype: u8,
    tag: u64,
    first_tx: u64,
    last_tx: u64,
    tx_count: u32,
    acked: bool,
    lost: bool,
    sparse: bool,
    sparse_left: u8,
    origin_us: u64,
}

const TOKEN: u64 = 1_000_000;

/// SACK_EXT at the start of a DATA payload (PROTOCOL.md §5: it is always
/// the first record when present). Malformed -> None (the owner's record
/// parser then rejects the datagram anyway).
fn peek_sack_ext(payload: &[u8]) -> Option<SackExt> {
    if payload.len() < 3 || payload[0] != rt::SACK_EXT {
        return None;
    }
    let len = u16::from_le_bytes([payload[1], payload[2]]) as usize;
    let body = payload.get(3..3 + len)?;
    match Record::decode_body(rt::SACK_EXT, body) {
        Ok(Record::SackExt(e)) => Some(e),
        _ => None,
    }
}

pub struct Link {
    pub cfg: LinkConfig,
    pub session_id: u64,
    tx_key: LaneKey,
    rx_key: LaneKey,
    /// Next datagram seq; 0 once [`crate::proto::crypto::SEQ_LAST`] was used
    /// (SEC-3: the link sends nothing more, so no nonce repeats).
    next_seq: u32,
    replay: ReplayWindow,
    pub rtt: RttEstimator,
    echo: Option<(u32, u64)>,
    last_echo_used: Option<u32>,
    r_next: u32,
    r_out: VecDeque<ROut>,
    r_out_bytes: usize,
    rto_backoff: u32,
    tlp_fired: bool,
    last_r_tx: u64,
    r_in_next: u32,
    r_in_buf: BTreeMap<u32, Record>,
    ack_due_at: Option<u64>,
    tokens: u64,
    tokens_at: u64,
    pub last_tx_us: u64,
    pub last_rx_us: u64,
    pub stats: LinkStats,
}

impl Link {
    pub fn new(cfg: LinkConfig, session_id: u64, tx_key: LaneKey, rx_key: LaneKey) -> Self {
        let rtt = RttEstimator::new(cfg.initial_rtt_us);
        Link {
            cfg,
            session_id,
            tx_key,
            rx_key,
            next_seq: 1,
            replay: ReplayWindow::new(),
            rtt,
            echo: None,
            last_echo_used: None,
            r_next: 1,
            r_out: VecDeque::new(),
            r_out_bytes: 0,
            rto_backoff: 0,
            tlp_fired: false,
            last_r_tx: 0,
            r_in_next: 1,
            r_in_buf: BTreeMap::new(),
            ack_due_at: None,
            tokens: 0,
            tokens_at: 0,
            last_tx_us: 0,
            last_rx_us: 0,
            stats: LinkStats::default(),
        }
    }

    pub fn tx_key(&self) -> &LaneKey {
        &self.tx_key
    }

    pub fn rx_key(&self) -> &LaneKey {
        &self.rx_key
    }

    /// SEC-3: the seq space of this session's send key is used up (after
    /// 2^32 - 1 datagrams); nothing more is sent and the session ends by
    /// the peer's silence timeout.
    pub fn exhausted(&self) -> bool {
        self.next_seq == 0
    }

    /// Continue sending at `seq` (SEC-3: a REJECT's one-datagram link starts
    /// at a random seq; tests of the seq exhaustion).
    pub fn set_next_seq(&mut self, seq: u32) {
        self.next_seq = seq;
    }

    // ------------------------------------------------------------ receive

    /// Cheap pre-check before tag verification.
    pub fn precheck(&self, seq: u32) -> bool {
        self.replay.check(seq)
    }

    pub fn highest_rx_seq(&self) -> u32 {
        self.replay.highest()
    }

    /// Authenticate and account a datagram whose header was decoded.
    /// On success processes timing and acks; returns whether it is the
    /// newest datagram seen (highest seq).
    pub fn receive(&mut self, now: u64, h: &Header, d: &[u8]) -> Result<RecvInfo, RecvError> {
        if !self.replay.check(h.seq) {
            self.stats.replayed += 1;
            return Err(RecvError::Replay);
        }
        let Some(plain) = self.rx_key.open_datagram(d) else {
            self.stats.bad_tag += 1;
            return Err(RecvError::BadTag);
        };
        let newest = self.replay.accept(h.seq);
        self.stats.dgrams_rx += 1;
        self.stats.bytes_rx += d.len() as u64;
        if self.stats.rx_accepted == 0 {
            self.stats.rx_seq_first = h.seq;
        }
        self.stats.rx_accepted += 1;
        if h.seq > self.stats.rx_seq_highest {
            self.stats.rx_seq_highest = h.seq;
        }
        if h.seq < self.stats.rx_seq_first {
            self.stats.rx_seq_first = h.seq;
        }
        self.last_rx_us = now;
        if newest {
            self.echo = Some((h.t_tx, now));
        }
        let mut echo_sent: Option<u64> = None;
        if h.echo {
            let now32 = now as u32;
            let age = now32.wrapping_sub(h.t_echo) as u64;
            if age < 10_000_000 && age <= now {
                echo_sent = Some(now - age);
                if self.last_echo_used != Some(h.t_echo) && age >= h.t_held as u64 {
                    self.last_echo_used = Some(h.t_echo);
                    self.rtt.on_sample(age - h.t_held as u64);
                }
            }
        }
        if h.kind == KIND_DATA {
            let ext = peek_sack_ext(payload_of(&plain)).filter(|e| e.base == h.r_ack);
            self.on_ack(h.r_ack, h.r_sack, ext.as_ref(), echo_sent);
        }
        Ok(RecvInfo {
            newest,
            echo_sent_us: echo_sent,
            plain,
        })
    }

    fn on_ack(&mut self, r_ack: u32, r_sack: u32, ext: Option<&SackExt>, echo_sent: Option<u64>) {
        let mut newly = false;
        let mut newest_acked_tx = 0u64;
        for o in self.r_out.iter_mut() {
            if o.acked || o.tx_count == 0 {
                continue;
            }
            let acked = o.rseq < r_ack
                || (o.rseq > r_ack
                    && o.rseq - r_ack - 1 < 32
                    && r_sack & (1u32 << (o.rseq - r_ack - 1)) != 0)
                || ext.map_or(false, |e| e.has(o.rseq));
            if acked {
                o.acked = true;
                o.lost = false;
                newly = true;
                newest_acked_tx = newest_acked_tx.max(o.last_tx);
            }
        }
        while let Some(f) = self.r_out.front() {
            if f.acked {
                self.r_out_bytes -= f.bytes.len();
                self.r_out.pop_front();
            } else {
                break;
            }
        }
        if newly {
            self.rto_backoff = 0;
            self.tlp_fired = false;
        }
        let reo = (self.rtt.srtt_us() / 4).max(1_000);
        for o in self.r_out.iter_mut() {
            if o.acked || o.lost || o.tx_count == 0 {
                continue;
            }
            if newest_acked_tx > 0 && o.last_tx + reo < newest_acked_tx {
                o.lost = true;
                self.stats.r_rack_lost += 1;
            } else if let Some(es) = echo_sent {
                if o.last_tx + reo < es {
                    o.lost = true;
                    self.stats.r_echo_lost += 1;
                }
            }
        }
    }

    /// Hand an R-lane record (in datagram order) to the reorder buffer.
    /// Returns the records now deliverable in rseq order.
    pub fn recv_r(&mut self, now: u64, rseq: u32, rec: Record) -> Vec<Record> {
        self.stats.r_rx += 1;
        let due = now + self.cfg.ack_delay_us;
        self.ack_due_at = Some(self.ack_due_at.map_or(due, |t| t.min(due)));
        if rseq < self.r_in_next || self.r_in_buf.contains_key(&rseq) {
            self.stats.r_rx_dup += 1;
            return Vec::new();
        }
        if rseq - self.r_in_next >= self.cfg.r_window {
            self.stats.r_rx_out_of_window += 1;
            return Vec::new();
        }
        if rseq != self.r_in_next {
            self.stats.r_rx_buffered += 1;
        }
        self.r_in_buf.insert(rseq, rec);
        let mut out = Vec::new();
        while let Some(r) = self.r_in_buf.remove(&self.r_in_next) {
            out.push(r);
            self.r_in_next += 1;
        }
        self.stats.r_delivered += out.len() as u64;
        out
    }

    pub fn r_in_next(&self) -> u32 {
        self.r_in_next
    }

    /// Received R records waiting in the reorder buffer for an earlier one
    /// (at most `r_window` - 1).
    pub fn r_in_buffered(&self) -> usize {
        self.r_in_buf.len()
    }

    fn sack_bits(&self) -> u32 {
        let mut bits = 0u32;
        for (&s, _) in self.r_in_buf.range(self.r_in_next + 1..self.r_in_next.saturating_add(33)) {
            bits |= 1 << (s - self.r_in_next - 1);
        }
        bits
    }

    /// Framed SACK_EXT for the current reorder buffer, if any record more
    /// than 32 beyond `r_in_next` is buffered (PROTOCOL.md §5).
    pub fn sack_ext_framed(&self) -> Option<Vec<u8>> {
        let base = self.r_in_next;
        let (&hi, _) = self.r_in_buf.iter().next_back()?;
        if hi <= base.saturating_add(32) {
            return None;
        }
        let nbits = (hi - base) as usize;
        let mut bits = vec![0u8; nbits.div_ceil(8).min(SACK_EXT_MAX_BYTES)];
        for (&s, _) in self.r_in_buf.range(base + 1..) {
            let i = (s - base - 1) as usize;
            if i / 8 < bits.len() {
                bits[i / 8] |= 1 << (i % 8);
            }
        }
        while bits.last() == Some(&0) {
            bits.pop();
        }
        if bits.is_empty() {
            return None;
        }
        Some(encode_framed(None, &Record::SackExt(SackExt { base, bits })))
    }

    // ------------------------------------------------------------ send

    /// Queue an R-lane record. `tag` is an owner label used by
    /// [`Link::void_r`]. Errors when the per-link cap would be exceeded.
    pub fn queue_r(&mut self, rec: &Record, tag: u64, sparse: bool, origin_us: u64) -> Result<u32, ()> {
        let rseq = self.r_next;
        let bytes = encode_framed(Some(rseq), rec);
        if self.r_out.len() >= self.cfg.r_window as usize
            || self.r_out_bytes + bytes.len() > self.cfg.r_bytes_cap
        {
            return Err(());
        }
        self.r_next += 1;
        self.r_out_bytes += bytes.len();
        self.stats.r_queued += 1;
        self.r_out.push_back(ROut {
            rseq,
            bytes,
            rtype: rec.rtype(),
            tag,
            first_tx: 0,
            last_tx: 0,
            tx_count: 0,
            acked: false,
            lost: false,
            sparse,
            sparse_left: 0,
            origin_us,
        });
        Ok(rseq)
    }

    /// SEY-5: queue an R-lane record given as type and body bytes (the
    /// spectator lane's records are not members' [`Record`]s; their bytes
    /// are built in `crate::spect_wire`). Same window, byte cap and
    /// retransmission as [`Link::queue_r`].
    pub fn queue_r_raw(&mut self, rtype: u8, body: &[u8], tag: u64, origin_us: u64) -> Result<u32, ()> {
        debug_assert_eq!(lane_of(rtype), Some(Lane::R));
        let rseq = self.r_next;
        let bytes = crate::spect_wire::frame_r(rseq, rtype, body);
        if self.r_out.len() >= self.cfg.r_window as usize || self.r_out_bytes + bytes.len() > self.cfg.r_bytes_cap {
            return Err(());
        }
        self.r_next += 1;
        self.r_out_bytes += bytes.len();
        self.stats.r_queued += 1;
        self.r_out.push_back(ROut {
            rseq,
            bytes,
            rtype,
            tag,
            first_tx: 0,
            last_tx: 0,
            tx_count: 0,
            acked: false,
            lost: false,
            sparse: false,
            sparse_left: 0,
            origin_us,
        });
        Ok(rseq)
    }

    /// Replace queued/unacked R records matching `pred(rtype, tag)` by NOP
    /// tombstones (keeps the rseq stream contiguous). Used to flush
    /// per-link queues on DISASSOC.
    pub fn void_r(&mut self, pred: impl Fn(u8, u64) -> bool) -> usize {
        let mut n = 0;
        for o in self.r_out.iter_mut() {
            if !o.acked && o.rtype != rt::NOP && pred(o.rtype, o.tag) {
                let nb = encode_framed(Some(o.rseq), &Record::Nop);
                self.r_out_bytes = self.r_out_bytes - o.bytes.len() + nb.len();
                o.bytes = nb;
                o.rtype = rt::NOP;
                o.sparse = false;
                o.sparse_left = 0;
                n += 1;
            }
        }
        n
    }

    pub fn r_unacked(&self) -> usize {
        self.r_out.len()
    }

    /// Records not yet acknowledged (r_unacked also counts SACKed records
    /// waiting behind an unacked one).
    pub fn r_outstanding(&self) -> usize {
        self.r_out.iter().filter(|o| !o.acked).count()
    }

    pub fn r_unacked_bytes(&self) -> usize {
        self.r_out_bytes
    }

    pub fn rto_us(&self) -> u64 {
        let base = (2 * self.rtt.srtt_us()).max(self.cfg.rto_min_us);
        let backed = base.saturating_mul(1u64 << self.rto_backoff.min(10));
        backed.min(self.cfg.rto_max_us.max(base))
    }

    pub fn pto_us(&self) -> u64 {
        (2 * self.rtt.srtt_us()).max(self.cfg.rto_min_us / 3)
    }

    /// Something must go out now (R data pending/lost, or an ack is due).
    pub fn wants_flush(&self, now: u64) -> bool {
        self.ack_due_at.map_or(false, |t| t <= now)
            || self
                .r_out
                .iter()
                .any(|o| !o.acked && (o.lost || o.tx_count == 0))
    }

    /// Earliest time at which `on_timers` or a flush has work.
    pub fn next_deadline(&self, now: u64) -> Option<u64> {
        let mut d: Option<u64> = self.ack_due_at;
        let mut m = |t: u64| d = Some(d.map_or(t, |x: u64| x.min(t)));
        let rto = self.rto_us();
        let mut newest_unacked: Option<u64> = None;
        for o in self.r_out.iter() {
            if o.acked {
                continue;
            }
            if o.lost || o.tx_count == 0 {
                m(now.max(self.next_token_time(now)));
            } else {
                m(o.last_tx + rto);
                newest_unacked = Some(newest_unacked.map_or(o.last_tx, |x| x.max(o.last_tx)));
            }
        }
        if !self.tlp_fired {
            if let Some(t) = newest_unacked {
                m(t.max(self.last_r_tx) + self.pto_us());
            }
        }
        d
    }

    fn next_token_time(&self, now: u64) -> u64 {
        if self.tokens >= TOKEN || self.tokens_at == 0 {
            return now;
        }
        let missing = TOKEN - self.tokens;
        let per_us = self.cfg.budget_per_frame * TOKEN;
        self.tokens_at + (missing * self.cfg.frame_us + per_us - 1) / per_us
    }

    /// Fire RTO / TLP timers.
    pub fn on_timers(&mut self, now: u64) {
        let rto = self.rto_us();
        let mut fired = false;
        for o in self.r_out.iter_mut() {
            if !o.acked && !o.lost && o.tx_count > 0 && o.last_tx + rto <= now {
                o.lost = true;
                fired = true;
            }
        }
        if fired {
            self.stats.r_rto_events += 1;
            self.rto_backoff = (self.rto_backoff + 1).min(10);
            return;
        }
        if !self.tlp_fired {
            let pto = self.pto_us();
            if let Some(o) = self
                .r_out
                .iter_mut()
                .rev()
                .find(|o| !o.acked && o.tx_count > 0)
            {
                if o.last_tx.max(self.last_r_tx) + pto <= now && !o.lost {
                    o.lost = true;
                    self.tlp_fired = true;
                    self.stats.r_tlp += 1;
                }
            }
        }
    }

    fn refill(&mut self, now: u64) {
        let cap = self.cfg.budget_per_frame * TOKEN;
        if self.tokens_at == 0 {
            self.tokens = cap;
            self.tokens_at = now;
            return;
        }
        let dt = now.saturating_sub(self.tokens_at);
        let add = dt.saturating_mul(self.cfg.budget_per_frame * TOKEN) / self.cfg.frame_us.max(1);
        self.tokens = (self.tokens.saturating_add(add)).min(cap);
        self.tokens_at = now;
    }

    pub fn make_header(&mut self, now: u64, kind: u8) -> Header {
        // SEC-3: no wrap (0 = used up; a seq-0 datagram is never sealed)
        let seq = self.next_seq;
        self.next_seq = self.next_seq.wrapping_add(1);
        let (echo, t_echo, t_held) = match self.echo {
            Some((t, rx)) if kind == KIND_DATA => {
                (true, t, now.saturating_sub(rx).min(u32::MAX as u64) as u32)
            }
            _ => (false, 0, 0),
        };
        let (r_ack, r_sack) = if kind == KIND_DATA {
            (self.r_in_next, self.sack_bits())
        } else {
            (0, 0)
        };
        Header {
            kind,
            echo,
            session_id: self.session_id,
            seq,
            r_ack,
            r_sack,
            t_tx: now as u32,
            t_echo,
            t_held,
        }
    }

    /// Test/fuzz helper: a correctly tagged DATA datagram whose record area
    /// is `payload` verbatim (not necessarily valid records; no SACK_EXT).
    pub fn build_raw(&mut self, now: u64, payload: &[u8]) -> Vec<u8> {
        let h = self.make_header(now, KIND_DATA);
        let mut w = Writer::new();
        h.encode(&mut w);
        let room = MAX_DATAGRAM - HEADER_LEN - TAG_LEN;
        w.bytes(&payload[..payload.len().min(room)]);
        let mut buf = w.buf;
        self.tx_key.seal_datagram(&mut buf);
        buf
    }

    /// Account a datagram built outside `build` (HELLO).
    pub fn note_sent(&mut self, now: u64, len: usize) {
        self.stats.dgrams_tx += 1;
        self.stats.bytes_tx += len as u64;
        self.last_tx_us = now;
    }

    /// Pack pending R records and the owner's items into as few datagrams
    /// as possible, within the frame budget and an optional byte cap
    /// (anti-amplification). `force` sends at least one datagram (frame
    /// keepalive / ack).
    pub fn build(
        &mut self,
        now: u64,
        items: Vec<OutItem>,
        force: bool,
        byte_cap: Option<usize>,
    ) -> BuildResult {
        if self.next_seq == 0 {
            // SEC-3: the send key's seq space is used up (never reuse a nonce)
            return BuildResult { datagrams: Vec::new(), unsent_keys: items.iter().map(|i| i.key).collect() };
        }
        self.refill(now);
        #[derive(Clone, Copy, PartialEq)]
        enum Src {
            Item(usize),
            R(usize),
            Sparse(usize),
        }
        struct Cand {
            prio: u8,
            order: u64,
            src: Src,
        }
        let mut cands: Vec<Cand> = Vec::with_capacity(items.len() + 8);
        for (i, it) in items.iter().enumerate() {
            cands.push(Cand {
                prio: it.prio,
                order: i as u64,
                src: Src::Item(i),
            });
        }
        for (i, o) in self.r_out.iter().enumerate() {
            if o.acked {
                continue;
            }
            if o.lost {
                cands.push(Cand {
                    prio: prio::R_RETX,
                    order: o.rseq as u64,
                    src: Src::R(i),
                });
            } else if o.tx_count == 0 {
                cands.push(Cand {
                    prio: prio::R_NEW,
                    order: o.rseq as u64,
                    src: Src::R(i),
                });
            } else if o.sparse_left > 0 {
                cands.push(Cand {
                    prio: prio::SPARSE,
                    order: o.rseq as u64,
                    src: Src::Sparse(i),
                });
            }
        }
        cands.sort_by_key(|c| (c.prio, c.order));
        let ack_due = self.ack_due_at.map_or(false, |t| t <= now);
        let has_real = cands.iter().any(|c| match c.src {
            Src::Sparse(_) => false,
            Src::Item(i) => items[i].prio < prio::REDUNDANT,
            Src::R(_) => true,
        });
        let mut res = BuildResult::default();
        if !(force || ack_due || has_real) {
            res.unsent_keys = items.iter().map(|i| i.key).collect();
            return res;
        }
        let mut cap_left = byte_cap.unwrap_or(usize::MAX);
        // Every DATA datagram carries the extended SACK first while it is
        // needed (records are at most MAX_RECORD, so it always fits).
        let ext = self.sack_ext_framed();
        let ext_len = ext.as_ref().map_or(0, |e| e.len());
        let mut cur: Option<(DatagramBuilder, u64)> = None;
        let mut sent = vec![false; cands.len()];
        let mut finished: Vec<OutDatagram> = Vec::new();
        for ci in 0..cands.len() {
            let src = cands[ci].src;
            let (bytes, origin): (&[u8], u64) = match src {
                Src::Item(i) => (&items[i].bytes, items[i].origin_us),
                Src::R(i) => {
                    let o = &self.r_out[i];
                    (&o.bytes, if o.tx_count == 0 { o.origin_us } else { 0 })
                }
                Src::Sparse(i) => (&self.r_out[i].bytes, 0),
            };
            if let Some((b, org)) = cur.as_mut() {
                if b.push(bytes) {
                    sent[ci] = true;
                    if origin != 0 && (*org == 0 || origin < *org) {
                        *org = origin;
                    }
                    continue;
                }
            }
            let opportunistic = match src {
                Src::Sparse(_) => true,
                Src::Item(i) => items[i].prio >= prio::REDUNDANT,
                Src::R(_) => false,
            };
            if opportunistic {
                continue;
            }
            // need a new datagram
            if let Some((b, org)) = cur.take() {
                let d = b.finish(&self.tx_key);
                cap_left = cap_left.saturating_sub(d.len());
                finished.push(OutDatagram {
                    bytes: d,
                    origin_us: org,
                });
            }
            let need = HEADER_LEN + TAG_LEN + ext_len + bytes.len();
            if self.tokens < TOKEN || cap_left < need {
                self.stats.budget_deferred += 1;
                continue;
            }
            self.tokens -= TOKEN;
            let h = {
                // inline make_header to avoid borrowing self twice
                let seq = self.next_seq;
                self.next_seq = self.next_seq.wrapping_add(1);
                let (echo, t_echo, t_held) = match self.echo {
                    Some((t, rx)) => (true, t, now.saturating_sub(rx).min(u32::MAX as u64) as u32),
                    None => (false, 0, 0),
                };
                let mut bits = 0u32;
                for (&s, _) in self
                    .r_in_buf
                    .range(self.r_in_next + 1..self.r_in_next.saturating_add(33))
                {
                    bits |= 1 << (s - self.r_in_next - 1);
                }
                Header {
                    kind: KIND_DATA,
                    echo,
                    session_id: self.session_id,
                    seq,
                    r_ack: self.r_in_next,
                    r_sack: bits,
                    t_tx: now as u32,
                    t_echo,
                    t_held,
                }
            };
            let mut b = DatagramBuilder::with_cap(&h, cap_left.min(MAX_DATAGRAM));
            if let Some(e) = ext.as_ref() {
                let pushed = b.push(e);
                debug_assert!(pushed, "SACK_EXT must fit");
            }
            let ok = b.push(bytes);
            debug_assert!(ok, "record larger than a datagram");
            sent[ci] = ok;
            cur = Some((b, origin));
        }
        if let Some((b, org)) = cur.take() {
            let d = b.finish(&self.tx_key);
            finished.push(OutDatagram {
                bytes: d,
                origin_us: org,
            });
        }
        if finished.is_empty() && (force || ack_due) && self.tokens >= TOKEN && cap_left >= HEADER_LEN + TAG_LEN + ext_len {
            self.tokens -= TOKEN;
            let h = self.make_header(now, KIND_DATA);
            let mut b = DatagramBuilder::new(&h);
            if let Some(e) = ext.as_ref() {
                b.push(e);
            }
            finished.push(OutDatagram {
                bytes: b.finish(&self.tx_key),
                origin_us: 0,
            });
            self.stats.ack_only_tx += 1;
        }
        // account
        let mut any_r_new = false;
        let mut any_r = false;
        for (ci, c) in cands.iter().enumerate() {
            match c.src {
                Src::Item(i) => {
                    if !sent[ci] {
                        res.unsent_keys.push(items[i].key);
                    }
                }
                Src::R(i) => {
                    if sent[ci] {
                        let sr = self.cfg.sparse_repeats;
                        let o = &mut self.r_out[i];
                        if o.tx_count == 0 {
                            o.first_tx = now;
                            self.stats.r_tx_first += 1;
                            any_r_new = true;
                            if o.sparse {
                                o.sparse_left = sr;
                            }
                        } else {
                            self.stats.r_retx += 1;
                        }
                        o.tx_count += 1;
                        o.last_tx = now;
                        o.lost = false;
                        any_r = true;
                    }
                }
                Src::Sparse(i) => {
                    if sent[ci] {
                        let o = &mut self.r_out[i];
                        o.sparse_left = o.sparse_left.saturating_sub(1);
                    }
                }
            }
        }
        if any_r {
            self.last_r_tx = now;
        }
        if any_r_new {
            self.tlp_fired = false;
        }
        if !finished.is_empty() {
            self.ack_due_at = None;
            self.last_tx_us = now;
            for d in &finished {
                self.stats.dgrams_tx += 1;
                self.stats.bytes_tx += d.bytes.len() as u64;
            }
        }
        res.datagrams = finished;
        res
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pair() -> (Link, Link) {
        let ka = LaneKey::new(&[1; 32], crate::proto::crypto::DIR_C2S);
        let kb = LaneKey::new(&[2; 32], crate::proto::crypto::DIR_S2C);
        let a = Link::new(LinkConfig::default(), 99, ka.clone(), kb.clone());
        let b = Link::new(LinkConfig::default(), 99, kb, ka);
        (a, b)
    }

    fn deliver(now: u64, to: &mut Link, d: &[u8]) -> Vec<Record> {
        let h = Header::decode(d).unwrap();
        let info = to.receive(now, &h, d).unwrap();
        let mut out = Vec::new();
        for f in parse_records(payload_of(&info.plain)).unwrap() {
            if let Some(s) = f.rseq {
                out.extend(to.recv_r(now, s, f.rec));
            } else {
                out.push(f.rec);
            }
        }
        out
    }

    #[test]
    fn r_lane_in_order_with_loss() {
        let (mut a, mut b) = pair();
        let mut now = 1_000;
        for i in 0..5u32 {
            a.queue_r(
                &Record::MemberEvent(MemberEvent {
                    slot: 1,
                    aid: 1,
                    event: 1,
                    reason: 0,
                    silent_ms: i as u16,
                    assoc_epoch: i,
                }),
                0,
                false,
                0,
            )
            .unwrap();
            let r = a.build(now, vec![], false, None);
            assert_eq!(r.datagrams.len(), 1);
            if i != 2 {
                let got = deliver(now + 10_000, &mut b, &r.datagrams[0].bytes);
                if i < 2 {
                    assert_eq!(got.len(), 1);
                } else {
                    assert!(got.is_empty() || i > 2);
                }
            }
            now += 20_000;
        }
        // b acks; a learns that 3 was lost via SACK/RACK
        let r = b.build(now, vec![], true, None);
        deliver(now + 10_000, &mut a, &r.datagrams[0].bytes);
        now += 20_000;
        assert!(a.wants_flush(now));
        let r = a.build(now, vec![], false, None);
        let got = deliver(now + 10_000, &mut b, &r.datagrams[0].bytes);
        let seq: Vec<u16> = got
            .iter()
            .map(|r| match r {
                Record::MemberEvent(m) => m.silent_ms,
                _ => 99,
            })
            .collect();
        assert_eq!(seq, vec![2, 3, 4]);
    }

    /// 100 records in flight, the datagram carrying the first 30 is lost:
    /// the receiver buffers 70 records, more than 32 beyond r_ack, so its
    /// datagrams start with SACK_EXT and the sender retransmits only what
    /// was lost (before SACK_EXT, records beyond the 32-bit SACK looked
    /// unacked and were resent too).
    #[test]
    fn sack_ext_keeps_wide_windows_exact() {
        let (mut a, mut b) = pair();
        let ev = |i: u32| {
            Record::MemberEvent(MemberEvent {
                slot: 1,
                aid: 1,
                event: 1,
                reason: 0,
                silent_ms: 0,
                assoc_epoch: i,
            })
        };
        let mut now = 1_000;
        for i in 0..30u32 {
            a.queue_r(&ev(i), 0, false, 0).unwrap();
        }
        let lost = a.build(now, vec![], false, None).datagrams;
        assert_eq!(lost.len(), 1);
        now += 40_000;
        for i in 30..100u32 {
            a.queue_r(&ev(i), 0, false, 0).unwrap();
        }
        let sent = a.build(now, vec![], false, None).datagrams;
        let mut delivered = 0;
        for d in &sent {
            delivered += deliver(now + 1_000, &mut b, &d.bytes).len();
        }
        assert_eq!(delivered, 0, "held behind the hole");
        let ext = b.sack_ext_framed().expect("SACK_EXT needed");
        assert_eq!(ext[0], rt::SACK_EXT);
        now += 10_000;
        let ack = b.build(now, vec![], true, None).datagrams;
        assert_eq!(ack.len(), 1);
        let ack_plain = b.tx_key().open_datagram(&ack[0].bytes).unwrap();
        let frames = parse_records(payload_of(&ack_plain)).unwrap();
        assert!(matches!(frames[0].rec, Record::SackExt(_)), "first record");
        let h = Header::decode(&ack[0].bytes).unwrap();
        a.receive(now + 1_000, &h, &ack[0].bytes).unwrap();
        assert_eq!(a.r_outstanding(), 30, "only the lost datagram's records stay unacked");
        assert!(a.wants_flush(now + 1_000), "marked lost (RACK)");
        // they are retransmitted, nothing else
        now += 2_000;
        let r = a.build(now, vec![], false, None);
        assert_eq!(a.stats.r_retx, 30);
        let mut got = Vec::new();
        for d in &r.datagrams {
            got.extend(deliver(now, &mut b, &d.bytes));
        }
        assert_eq!(got.len(), 100, "everything delivered in order");
        assert!(b.sack_ext_framed().is_none());
    }

    #[test]
    fn rto_fires() {
        let (mut a, _b) = pair();
        a.queue_r(&Record::Nop, 0, false, 0).unwrap();
        let r = a.build(1000, vec![], false, None);
        assert_eq!(r.datagrams.len(), 1);
        let dl = a.next_deadline(1000).unwrap();
        assert!(dl > 1000);
        a.on_timers(dl);
        assert!(a.wants_flush(dl));
        assert_eq!(a.stats.r_rto_events + a.stats.r_tlp, 1);
    }

    #[test]
    fn budget_limits_datagrams() {
        let (mut a, _b) = pair();
        let items: Vec<OutItem> = (0..20)
            .map(|k| OutItem {
                bytes: encode_framed(None, &Record::PathChallenge([k as u8; 8])).into_iter().chain(std::iter::empty()).collect(),
                prio: prio::U,
                key: k,
                origin_us: 0,
            })
            .collect();
        // make each item big by using DS_SET instead
        let big: Vec<OutItem> = (0..20)
            .map(|k| OutItem {
                bytes: encode_framed(
                    None,
                    &Record::DsSet(DsSet {
                        ds_epoch: 1,
                        n: k as u32,
                        recv_bitmap: 0xFF,
                        data_len: 32,
                        data: vec![0; 256],
                    }),
                ),
                prio: prio::F,
                key: k,
                origin_us: 0,
            })
            .collect();
        let r = a.build(1, big, false, None);
        assert_eq!(r.datagrams.len(), 4);
        assert_eq!(r.unsent_keys.len(), 20 - 16);
        let r2 = a.build(2, items, false, None);
        assert!(r2.datagrams.is_empty()); // no tokens left
    }

    /// SEC-3: the last seq is sent once, then the link sends nothing (no
    /// wrap, no nonce reuse); the payload is not readable on the wire.
    #[test]
    fn seq_space_ends_the_session() {
        let (mut a, mut b) = pair();
        a.set_next_seq(u32::MAX - 1);
        let mut now = 1_000_000;
        let mut seqs = Vec::new();
        for _ in 0..4 {
            now += 20_000;
            for d in a.build(now, vec![], true, None).datagrams {
                let h = Header::decode(&d.bytes).unwrap();
                seqs.push(h.seq);
                b.receive(now, &h, &d.bytes).unwrap();
            }
        }
        assert_eq!(seqs, vec![u32::MAX - 1, u32::MAX]);
        assert!(a.exhausted());
        let r = a.build(now + 40_000, vec![OutItem { bytes: encode_framed(None, &Record::Bye(Bye { reason: 0 })), prio: prio::CONTROL, key: 5, origin_us: 0 }], true, None);
        assert!(r.datagrams.is_empty());
        assert_eq!(r.unsent_keys, vec![5]);
    }

    #[test]
    fn payload_is_encrypted_and_bound_to_the_header() {
        let (mut a, mut b) = pair();
        let ev = Record::MemberEvent(MemberEvent { slot: 1, aid: 1, event: 1, reason: 0, silent_ms: 0, assoc_epoch: 1 });
        a.queue_r(&ev, 0, false, 0).unwrap();
        let d = a.build(1_000, vec![], false, None).datagrams.remove(0).bytes;
        let plain = a.tx_key().open_datagram(&d).unwrap();
        assert_ne!(payload_of(&d), payload_of(&plain));
        // a changed header byte (here t_tx) fails the tag
        let mut bad = d.clone();
        bad[24] ^= 1;
        let h = Header::decode(&bad).unwrap();
        assert_eq!(b.receive(2_000, &h, &bad), Err(RecvError::BadTag));
        let h = Header::decode(&d).unwrap();
        assert!(b.receive(2_000, &h, &d).is_ok());
    }
}
