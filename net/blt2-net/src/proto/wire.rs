//! B2W/3 wire format (PLAN §4.1; SEC-3 3.5). All integers are little-endian.
//!
//! Datagram = header (36 B) | sealed payload | tag (16 B), total <= 1200 B.
//! HELLO datagrams are exactly 256 B. The payload is ChaCha20-Poly1305
//! encrypted under the session's directional key; the header (and a HELLO's
//! first [`HELLO_CLEAR`] body bytes) is the AAD (see [`super::crypto`]).
//! B2W/2 (3.1) had the same layout with a clear payload and an 8-byte
//! HMAC-SHA256 tag; the version byte tells them apart.
//!
//! The decoder is strict: every length, count, aid, slot, port and size is
//! bounds-checked, reserved fields must be zero and record bodies must be
//! consumed exactly. As a consequence the encoding is canonical:
//! `encode(decode(b)) == b` for every accepted `b` (checked by the fuzzer).
//! The full byte layout is documented in PROTOCOL.md.

use std::fmt;

pub const MAGIC: u16 = 0x57B2;
pub const VERSION: u8 = 3;
/// Protocol version carried in HELLO/WELCOME.
pub const PROTO_VERSION: u16 = 3;
pub const HEADER_LEN: usize = 36;
pub const TAG_LEN: usize = super::crypto::AEAD_TAG_LEN;
/// HELLO body bytes sent in clear (as AAD): proto u16, flags u16, ticket_id[16].
pub const HELLO_CLEAR: usize = 20;
pub const MAX_DATAGRAM: usize = 1200;
pub const HELLO_LEN: usize = 256;
pub const HELLO_BODY_LEN: usize = 64;
/// Largest record area in a DATA datagram.
pub const MAX_PAYLOAD: usize = MAX_DATAGRAM - HEADER_LEN - TAG_LEN;

/// At most 8 stations: parent aid 0 plus children aids 1..=7.
pub const MAX_STATIONS: usize = 8;
pub const MAX_AID: u8 = 7;
pub const MAX_SLOT: u8 = 7;
pub const NO_SLOT: u8 = 0xFF;
pub const NO_AID: u8 = 0xFF;
/// WM_SIZE_MP_DATA_MAX (libntr wm.h:168).
pub const MP_DATA_MAX: usize = 512;
/// WM_DS_DATA_SIZE (libntr wm.h:389): dataLength * stationNumber <= 508.
pub const DS_DATA_MAX: usize = 508;
pub const SSID_LEN: usize = 24;
pub const PPARAM_MAX: usize = 64;
pub const GINFO_MAX: usize = 128;
pub const MAX_ROUND_PKTS: usize = 16;
pub const NUM_PORTS: u8 = 16;

/// R lane window, both directions (protocol constant): a sender keeps at
/// most this many unacked records per link (more wait in the sender's own
/// queue), and a receiver buffers out-of-order records up to this far
/// ahead of `r_ack`. Sized for throughput on the parent's downlink, which
/// carries one WM_REPLY per child per round: W = 25 (the top of the E0
/// sweep) puts 7 x 25 = 175 replies in flight, plus control records.
pub const R_WINDOW: u32 = 512;
/// SACK_EXT bitmap size limit: covers rseq r_ack+1 .. r_ack+R_WINDOW-1.
pub const SACK_EXT_MAX_BYTES: usize = (R_WINDOW as usize) / 8;
/// Largest framed SACK_EXT record (type, len, base, nbytes, rsv, bitmap).
pub const SACK_EXT_FRAMED_MAX: usize = 3 + 6 + SACK_EXT_MAX_BYTES;
/// Largest framed record of any other type: every DATA datagram must be
/// able to carry a full SACK_EXT in front of its largest record.
pub const MAX_RECORD: usize = MAX_PAYLOAD - SACK_EXT_FRAMED_MAX;

/// Datagram kinds (header flags bits 0-1).
pub const KIND_DATA: u8 = 0;
pub const KIND_HELLO: u8 = 1;
pub const FLAG_KIND_MASK: u8 = 0x03;
/// t_echo / t_held are valid.
pub const FLAG_ECHO: u8 = 0x04;
pub const FLAG_RESERVED: u8 = 0xF8;

/// Record type codes. Lane is implied by the range:
/// 0x00-0x2F R (reliable ordered, carries rseq), 0x30-0x3F C (control,
/// unreliable), 0x40-0x5F F (frame-indexed window), 0x60-0x7F U (latest wins).
pub mod rt {
    pub const NOP: u8 = 0x00;
    pub const ASSOC_REQ: u8 = 0x01;
    pub const ASSOC_RESP: u8 = 0x02;
    pub const DISASSOC: u8 = 0x03;
    pub const PARENT_STATE: u8 = 0x04;
    pub const MEMBER_EVENT: u8 = 0x05;
    pub const WM_ROUND: u8 = 0x06;
    pub const WM_REPLY: u8 = 0x07;
    pub const DS_OPEN: u8 = 0x08;
    pub const DS_CLOSE: u8 = 0x09;
    pub const WELCOME: u8 = 0x30;
    pub const REJECT: u8 = 0x31;
    pub const BYE: u8 = 0x32;
    pub const SACK_EXT: u8 = 0x33;
    pub const DS_INPUT: u8 = 0x40;
    pub const DS_SET: u8 = 0x41;
    pub const DS_ACK: u8 = 0x42;
    /// V22 online party: the owner's per-input keys of its virtual stations.
    pub const PARTY_INPUT: u8 = 0x43;
    pub const BEACON: u8 = 0x60;
    pub const STATS: u8 = 0x61;
    pub const ECHO: u8 = 0x62;
    pub const PATH_CHALLENGE: u8 = 0x63;
    pub const PATH_RESPONSE: u8 = 0x64;
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Lane {
    R,
    C,
    F,
    U,
}

pub fn lane_of(rtype: u8) -> Option<Lane> {
    match rtype {
        0x00..=0x2F => Some(Lane::R),
        0x30..=0x3F => Some(Lane::C),
        0x40..=0x5F => Some(Lane::F),
        0x60..=0x7F => Some(Lane::U),
        _ => None,
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum WireError {
    TooShort,
    TooLong,
    BadMagic,
    BadVersion(u8),
    BadFlags(u8),
    BadHelloLength(usize),
    HelloPadding,
    UnknownRecord(u8),
    Truncated(&'static str),
    BadField(u8, &'static str),
    BadLength(u8),
    Reserved(u8),
    BadTag,
}

impl fmt::Display for WireError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{:?}", self)
    }
}

impl std::error::Error for WireError {}

pub type WireResult<T> = Result<T, WireError>;

// ---------------------------------------------------------------- helpers

pub struct Writer {
    pub buf: Vec<u8>,
}

impl Writer {
    pub fn new() -> Self {
        Writer { buf: Vec::with_capacity(64) }
    }
    pub fn with(buf: Vec<u8>) -> Self {
        Writer { buf }
    }
    pub fn u8(&mut self, v: u8) {
        self.buf.push(v);
    }
    pub fn u16(&mut self, v: u16) {
        self.buf.extend_from_slice(&v.to_le_bytes());
    }
    pub fn u32(&mut self, v: u32) {
        self.buf.extend_from_slice(&v.to_le_bytes());
    }
    pub fn u64(&mut self, v: u64) {
        self.buf.extend_from_slice(&v.to_le_bytes());
    }
    pub fn bytes(&mut self, v: &[u8]) {
        self.buf.extend_from_slice(v);
    }
    pub fn zeros(&mut self, n: usize) {
        self.buf.resize(self.buf.len() + n, 0);
    }
}

impl Default for Writer {
    fn default() -> Self {
        Self::new()
    }
}

pub struct Reader<'a> {
    b: &'a [u8],
    pos: usize,
    what: &'static str,
}

impl<'a> Reader<'a> {
    pub fn new(b: &'a [u8], what: &'static str) -> Self {
        Reader { b, pos: 0, what }
    }
    pub fn remaining(&self) -> usize {
        self.b.len() - self.pos
    }
    fn take(&mut self, n: usize) -> WireResult<&'a [u8]> {
        if self.remaining() < n {
            return Err(WireError::Truncated(self.what));
        }
        let s = &self.b[self.pos..self.pos + n];
        self.pos += n;
        Ok(s)
    }
    pub fn u8(&mut self) -> WireResult<u8> {
        Ok(self.take(1)?[0])
    }
    pub fn u16(&mut self) -> WireResult<u16> {
        let s = self.take(2)?;
        Ok(u16::from_le_bytes([s[0], s[1]]))
    }
    pub fn u32(&mut self) -> WireResult<u32> {
        let s = self.take(4)?;
        Ok(u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
    }
    pub fn u64(&mut self) -> WireResult<u64> {
        let s = self.take(8)?;
        let mut a = [0u8; 8];
        a.copy_from_slice(s);
        Ok(u64::from_le_bytes(a))
    }
    pub fn bytes(&mut self, n: usize) -> WireResult<&'a [u8]> {
        self.take(n)
    }
    pub fn arr<const N: usize>(&mut self) -> WireResult<[u8; N]> {
        let s = self.take(N)?;
        let mut a = [0u8; N];
        a.copy_from_slice(s);
        Ok(a)
    }
    pub fn rest(&mut self) -> &'a [u8] {
        let s = &self.b[self.pos..];
        self.pos = self.b.len();
        s
    }
}

fn need(cond: bool, t: u8, what: &'static str) -> WireResult<()> {
    if cond {
        Ok(())
    } else {
        Err(WireError::BadField(t, what))
    }
}

fn zero8(v: u8, t: u8) -> WireResult<()> {
    if v == 0 {
        Ok(())
    } else {
        Err(WireError::Reserved(t))
    }
}

fn zero16(v: u16, t: u8) -> WireResult<()> {
    if v == 0 {
        Ok(())
    } else {
        Err(WireError::Reserved(t))
    }
}

fn aid_ok(a: u8) -> bool {
    a <= MAX_AID
}

fn slot_ok(s: u8) -> bool {
    s <= MAX_SLOT
}

// ---------------------------------------------------------------- header

#[derive(Clone, Copy, Debug, PartialEq, Eq, Default)]
pub struct Header {
    pub kind: u8,
    pub echo: bool,
    pub session_id: u64,
    /// Datagram sequence number (>= 1), per direction.
    pub seq: u32,
    /// Next R-lane record sequence the sender expects from the peer
    /// (all records < r_ack were delivered).
    pub r_ack: u32,
    /// Bit i set: R record r_ack + 1 + i was received.
    pub r_sack: u32,
    /// Sender clock, microseconds (wrapping).
    pub t_tx: u32,
    /// Last t_tx received from the peer (valid if `echo`).
    pub t_echo: u32,
    /// Microseconds between receiving t_echo and sending this datagram.
    pub t_held: u32,
}

impl Header {
    pub fn flags(&self) -> u8 {
        (self.kind & FLAG_KIND_MASK) | if self.echo { FLAG_ECHO } else { 0 }
    }

    pub fn encode(&self, w: &mut Writer) {
        w.u16(MAGIC);
        w.u8(VERSION);
        w.u8(self.flags());
        w.u64(self.session_id);
        w.u32(self.seq);
        w.u32(self.r_ack);
        w.u32(self.r_sack);
        w.u32(self.t_tx);
        w.u32(self.t_echo);
        w.u32(self.t_held);
    }

    /// Decode and structurally validate the header of a full datagram
    /// (including tag). Does not check the tag.
    pub fn decode(d: &[u8]) -> WireResult<Header> {
        if d.len() < HEADER_LEN + TAG_LEN {
            return Err(WireError::TooShort);
        }
        if d.len() > MAX_DATAGRAM {
            return Err(WireError::TooLong);
        }
        let mut r = Reader::new(d, "header");
        if r.u16()? != MAGIC {
            return Err(WireError::BadMagic);
        }
        let v = r.u8()?;
        if v != VERSION {
            return Err(WireError::BadVersion(v));
        }
        let flags = r.u8()?;
        let kind = flags & FLAG_KIND_MASK;
        if flags & FLAG_RESERVED != 0 || kind > KIND_HELLO {
            return Err(WireError::BadFlags(flags));
        }
        let h = Header {
            kind,
            echo: flags & FLAG_ECHO != 0,
            session_id: r.u64()?,
            seq: r.u32()?,
            r_ack: r.u32()?,
            r_sack: r.u32()?,
            t_tx: r.u32()?,
            t_echo: r.u32()?,
            t_held: r.u32()?,
        };
        if !h.echo && (h.t_echo != 0 || h.t_held != 0) {
            return Err(WireError::BadFlags(flags));
        }
        if h.seq == 0 || h.session_id == 0 {
            return Err(WireError::BadFlags(flags));
        }
        if kind == KIND_HELLO && d.len() != HELLO_LEN {
            return Err(WireError::BadHelloLength(d.len()));
        }
        Ok(h)
    }
}

/// The clear (AAD) prefix of a datagram: the header, plus [`HELLO_CLEAR`]
/// body bytes for a HELLO (flags byte 3, kind bits 0-1). `d` may be with or
/// without its tag.
pub fn clear_len(d: &[u8]) -> usize {
    if d.len() > 3 && d[3] & FLAG_KIND_MASK == KIND_HELLO {
        HEADER_LEN + HELLO_CLEAR
    } else {
        HEADER_LEN
    }
    .min(d.len())
}

/// The flags field of a HELLO datagram (clear part; 0 member, 1 spectator).
pub fn hello_flags(d: &[u8]) -> Option<u16> {
    d.get(HEADER_LEN + 2..HEADER_LEN + 4).map(|b| u16::from_le_bytes([b[0], b[1]]))
}

/// The ticket id of a HELLO datagram, read from its clear part (the relay
/// needs it to find the key before anything else can be read).
pub fn hello_ticket_id(d: &[u8]) -> Option<[u8; 16]> {
    d.get(HEADER_LEN + 4..HEADER_LEN + 20).map(|b| b.try_into().unwrap())
}

/// Split a datagram into (authenticated part, tag).
pub fn split_tag(d: &[u8]) -> (&[u8], &[u8]) {
    let n = d.len() - TAG_LEN;
    (&d[..n], &d[n..])
}

/// Payload (records or HELLO body) of a datagram: between header and tag.
pub fn payload_of(d: &[u8]) -> &[u8] {
    &d[HEADER_LEN..d.len() - TAG_LEN]
}

// ---------------------------------------------------------------- HELLO

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hello {
    pub proto: u16,
    pub ticket_id: [u8; 16],
    pub mac: [u8; 6],
    pub build_hash: [u8; 8],
    pub rom_sha1: [u8; 20],
    /// Client wall clock (Unix ms). A new session for the same ticket must
    /// carry a larger value than the last accepted one (HELLO replay guard).
    pub client_time_ms: u64,
}

impl Hello {
    pub fn encode_body(&self, w: &mut Writer) {
        let start = w.buf.len();
        w.u16(self.proto);
        w.u16(0); // flags
        w.bytes(&self.ticket_id);
        w.bytes(&self.mac);
        w.u16(0);
        w.bytes(&self.build_hash);
        w.bytes(&self.rom_sha1);
        w.u64(self.client_time_ms);
        debug_assert_eq!(w.buf.len() - start, HELLO_BODY_LEN);
        // pad to HELLO_LEN - TAG_LEN total
        let target = HELLO_LEN - TAG_LEN;
        let cur = w.buf.len();
        w.zeros(target - cur);
    }

    pub fn decode(payload: &[u8]) -> WireResult<Hello> {
        if payload.len() != HELLO_LEN - HEADER_LEN - TAG_LEN {
            return Err(WireError::BadHelloLength(payload.len()));
        }
        let mut r = Reader::new(payload, "hello");
        let proto = r.u16()?;
        let flags = r.u16()?;
        if flags != 0 {
            return Err(WireError::Reserved(0xFF));
        }
        let ticket_id = r.arr::<16>()?;
        let mac = r.arr::<6>()?;
        if r.u16()? != 0 {
            return Err(WireError::Reserved(0xFF));
        }
        let build_hash = r.arr::<8>()?;
        let rom_sha1 = r.arr::<20>()?;
        let client_time_ms = r.u64()?;
        if r.rest().iter().any(|&b| b != 0) {
            return Err(WireError::HelloPadding);
        }
        Ok(Hello {
            proto,
            ticket_id,
            mac,
            build_hash,
            rom_sha1,
            client_time_ms,
        })
    }
}

// ---------------------------------------------------------------- records

/// ASSOC_REQ: child -> relay -> parent (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AssocReq {
    pub bss_epoch: u32,
    /// 0 from the child; the relay assigns it when forwarding to the parent.
    pub assoc_epoch: u32,
    pub req_id: u16,
    /// NO_SLOT from the child; the relay fills it.
    pub child_slot: u8,
    pub mac: [u8; 6],
    pub ssid: [u8; SSID_LEN],
}

/// ASSOC_RESP result codes.
pub mod assoc_result {
    pub const OK: u8 = 0;
    pub const NO_ENTRY: u8 = 1;
    pub const OVER_MAX: u8 = 2;
    pub const REFUSED: u8 = 3;
    /// Relay: the request named an old bss_epoch.
    pub const STALE: u8 = 4;
    /// Relay: the parent did not become ready within T_connect.
    pub const TIMEOUT: u8 = 5;
    /// Relay: no parent session in the room.
    pub const NO_PARENT: u8 = 6;
}

/// ASSOC_RESP: parent -> relay -> child (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AssocResp {
    pub bss_epoch: u32,
    pub assoc_epoch: u32,
    pub req_id: u16,
    pub child_slot: u8,
    pub result: u8,
    pub aid: u8,
    pub parent_max: u16,
    pub child_max: u16,
}

pub mod disassoc_origin {
    pub const PARENT: u8 = 0;
    pub const CHILD: u8 = 1;
    pub const RELAY_TIMEOUT: u8 = 2;
    pub const RELAY_RESET: u8 = 3;
}

/// DISASSOC: either direction (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Disassoc {
    pub bss_epoch: u32,
    pub assoc_epoch: u32,
    pub aid: u8,
    pub origin: u8,
    pub reason: u16,
    pub child_slot: u8,
}

pub mod parent_state {
    pub const STARTED: u8 = 1;
    pub const MP_STARTED: u8 = 2;
    pub const MP_ENDED: u8 = 3;
    pub const ENDED: u8 = 4;
    pub const RESET: u8 = 5;
    pub const ENTRY: u8 = 6;
    /// Relay-generated: the parent's transport went silent > T_drop.
    pub const LOST: u8 = 7;
}

/// PARENT_STATE: parent -> relay -> children (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ParentState {
    pub bss_epoch: u32,
    pub state: u8,
    pub entry_open: bool,
    pub max_entry: u8,
    pub parent_max: u16,
    pub child_max: u16,
    pub mac: [u8; 6],
}

pub mod member_event {
    pub const JOINED: u8 = 1;
    pub const STALLED: u8 = 2;
    pub const RESUMED: u8 = 3;
    pub const GONE: u8 = 4;
    pub const LEFT: u8 = 5;
}

/// MEMBER_EVENT: relay -> runner (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MemberEvent {
    pub slot: u8,
    pub aid: u8,
    pub event: u8,
    pub reason: u8,
    pub silent_ms: u16,
    pub assoc_epoch: u32,
}

/// One MP packet inside a round or reply.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WmPacket {
    pub dest: u16,
    pub port: u8,
    pub prio: u8,
    pub data: Vec<u8>,
}

/// WM_ROUND: parent -> relay -> each associated child (R). The relay sends
/// each child the round header plus only the packets whose dest has its bit.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WmRound {
    pub bss_epoch: u32,
    /// 0 from the parent; the child's assoc_epoch on relay -> child.
    pub assoc_epoch: u32,
    pub round: u32,
    pub flags: u8,
    pub pkts: Vec<WmPacket>,
}

/// WM_REPLY: child -> relay -> parent (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WmReply {
    pub bss_epoch: u32,
    pub assoc_epoch: u32,
    pub round: u32,
    pub aid: u8,
    pub pkts: Vec<WmPacket>,
}

/// DS_OPEN: station -> relay (Start), and relay -> station (membership
/// notification carrying L, K_s and J_s) (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsOpen {
    pub ds_epoch: u32,
    pub bss_epoch: u32,
    pub port: u8,
    pub aid: u8,
    pub aid_bitmap: u16,
    pub data_len: u16,
    pub l: u8,
    /// `ds_open_flags` (M5 close; the byte after `l`, reserved and zero
    /// before, so a zero byte keeps its old meaning).
    pub flags: u8,
    pub k: u32,
    pub j: u32,
}

/// DS_OPEN flags. `KIDS_AT_OPEN`: the parent had an MP-ready child at its
/// Start, so its start sets went out with children (seqNum = the port
/// sequence) instead of NO_CHILD (seqNum 0xFFFF). The parent sets it, the
/// relay copies it into every member's DS_OPEN, and a child numbers
/// seqNum[]/currentSeqNum as the host (PLAN §3.6 "as native does").
/// Any other bit is rejected.
pub mod ds_open_flags {
    pub const KIDS_AT_OPEN: u8 = 0x01;
    pub const KNOWN: u8 = 0x01;
}

pub mod ds_close_reason {
    pub const END: u8 = 0;
    pub const PARENT_CLOSED: u8 = 1;
    pub const HALTED: u8 = 2;
    pub const SUPERSEDED: u8 = 3;
    pub const RESET: u8 = 4;
}

/// DS_CLOSE flags (the u16 after `reason`, reserved and zero before M6 fix).
/// `FINAL`: a u32 `final_n` follows -- the last set the relay composed in
/// this session (M6 quit fix, PLAN §8.1 M6 ruling 1). The relay sends it on
/// a graceful close of the parent's session (RESET/END, the parent's own
/// End), ahead of the children's deauthentication on the same R lane; a
/// child keeps receiving (and consuming) sets up to `final_n` before it
/// applies that deauthentication. Any other bit is rejected.
pub mod ds_close_flags {
    pub const FINAL: u16 = 0x0001;
    pub const KNOWN: u16 = 0x0001;
}

/// DS_CLOSE (R).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsClose {
    pub ds_epoch: u32,
    pub aid: u8,
    pub reason: u8,
    /// `ds_close_flags::FINAL`: the last composed set of the session (M6 fix).
    /// None encodes the pre-M6-fix 8-byte body (flags 0).
    pub final_n: Option<u32>,
}

pub mod role {
    pub const PARENT: u8 = 0;
    pub const CHILD: u8 = 1;
}

pub mod mode {
    pub const LAN: u8 = 0;
    pub const DEDICATED: u8 = 1;
}

/// WELCOME: relay -> runner (C), answer to an authenticated HELLO.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Welcome {
    pub proto: u16,
    pub role: u8,
    pub slot: u8,
    pub mode: u8,
    pub max_stations: u8,
    pub t_drop_ms: u32,
    pub server_flags: u32,
}

pub mod reject_reason {
    pub const VERSION: u8 = 1;
    pub const BAD_TICKET: u8 = 2;
    pub const EXPIRED: u8 = 3;
    pub const BUILD_MISMATCH: u8 = 4;
    pub const STALE_HELLO: u8 = 5;
    pub const ROOM_CLOSED: u8 = 6;
    pub const PROTOCOL: u8 = 7;
}

/// WELCOME.server_flags bits.
pub mod server_flags {
    /// V22: the relay accepts PARTY_INPUT (virtual stations of an owner).
    pub const PARTY: u32 = 0x0000_0001;
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Reject {
    pub reason: u8,
}

pub mod bye_reason {
    pub const QUIT: u8 = 0;
    pub const REPLACED: u8 = 1;
    pub const PROTOCOL: u8 = 2;
    pub const QUEUE_CAP: u8 = 3;
    pub const ROOM_CLOSED: u8 = 4;
    pub const TIMEOUT: u8 = 5;
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bye {
    pub reason: u8,
}

/// SACK_EXT (C): extended selective ack for the R lane. Sent as the
/// **first** record of every DATA datagram while the sender has buffered
/// R records more than 32 beyond its `r_ack` (the header SACK covers only
/// 32). `base` must equal the header's `r_ack`; bit i (byte i/8, bit i%8,
/// LSB first) set = record base + 1 + i received. Canonical: 1..=64 bytes,
/// last byte non-zero. A datagram without SACK_EXT tells the peer that no
/// record beyond r_ack + 32 is buffered.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SackExt {
    pub base: u32,
    pub bits: Vec<u8>,
}

impl SackExt {
    /// Whether record `rseq` is acknowledged by this bitmap.
    pub fn has(&self, rseq: u32) -> bool {
        if rseq <= self.base {
            return false;
        }
        let i = (rseq - self.base - 1) as usize;
        i / 8 < self.bits.len() && self.bits[i / 8] & (1 << (i % 8)) != 0
    }
    /// Highest rseq this bitmap can describe.
    pub fn horizon(&self) -> u32 {
        self.base.saturating_add(self.bits.len() as u32 * 8)
    }
}

/// DS_INPUT: station -> relay (F). Inputs first_i .. first_i+count-1, each
/// data_len bytes. Runners repeat every unacked input in every datagram.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsInput {
    pub ds_epoch: u32,
    pub first_i: u32,
    pub count: u8,
    pub data_len: u16,
    pub data: Vec<u8>,
}

/// V22 PARTY_INPUT: owner -> relay (F). Keys of the owner's `nv` virtual
/// stations for its DataSharing inputs first_i .. first_i+count-1:
/// `keys[(i - first_i) * nv + v]` is virtual station v's raw DS key bits
/// (mask [`PARTY_KEY_MASK`]) for the owner's input i; v follows the
/// launch's party list (ascending slot). It precedes the DS_INPUT of the
/// same inputs in the same datagram (PROTOCOL.md §7 item 12).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PartyInput {
    pub ds_epoch: u32,
    pub first_i: u32,
    pub count: u8,
    pub nv: u8,
    pub keys: Vec<u16>,
}

/// PAD_Read's mask (A B SELECT START RIGHT LEFT UP DOWN R L X Y, debug bit 13).
pub const PARTY_KEY_MASK: u16 = 0x2FFF;
/// Virtual stations of one owner at most (8 stations, the owner included).
pub const PARTY_NV_MAX: u8 = 7;

/// DS_SET: relay -> station (F). Slots for the aids in recv_bitmap, in aid
/// order, data_len bytes each.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsSet {
    pub ds_epoch: u32,
    pub n: u32,
    pub recv_bitmap: u16,
    pub data_len: u16,
    pub data: Vec<u8>,
}

impl DsSet {
    /// Slot for `aid`, if present.
    pub fn slot(&self, aid: u8) -> Option<&[u8]> {
        if aid > MAX_AID || self.recv_bitmap & (1 << aid) == 0 {
            return None;
        }
        let idx = (self.recv_bitmap & ((1u16 << aid) - 1)).count_ones() as usize;
        let dl = self.data_len as usize;
        self.data.get(idx * dl..idx * dl + dl)
    }
}

/// DS_ACK (F): runner -> relay: next set needed + SACK of later sets;
/// relay -> runner: next input needed (sack unused, 0).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DsAck {
    pub ds_epoch: u32,
    pub next: u32,
    pub sack: u32,
}

/// BEACON (U): parent -> relay -> room members. Latest (bss_epoch, version)
/// wins.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Beacon {
    pub bss_epoch: u32,
    pub version: u32,
    /// bit0 parent active, bit1 entry open.
    pub flags: u8,
    pub pparam: Vec<u8>,
    pub ginfo: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StatsEntry {
    pub slot: u8,
    pub aid: u8,
    pub flags: u8,
    pub rtt_us: u32,
}

/// STATS (U): relay -> runner, ~1 Hz.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stats {
    pub rtt_us: u32,
    pub rttvar_us: u32,
    pub loss_ppm: u32,
    pub entries: Vec<StatsEntry>,
}

/// ECHO (U): RTT probe / keepalive. flags bit0 = reply.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Echo {
    pub nonce: u32,
    pub reply: bool,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Record {
    Nop,
    AssocReq(AssocReq),
    AssocResp(AssocResp),
    Disassoc(Disassoc),
    ParentState(ParentState),
    MemberEvent(MemberEvent),
    WmRound(WmRound),
    WmReply(WmReply),
    DsOpen(DsOpen),
    DsClose(DsClose),
    Welcome(Welcome),
    Reject(Reject),
    Bye(Bye),
    SackExt(SackExt),
    DsInput(DsInput),
    DsSet(DsSet),
    DsAck(DsAck),
    PartyInput(PartyInput),
    Beacon(Beacon),
    Stats(Stats),
    Echo(Echo),
    PathChallenge([u8; 8]),
    PathResponse([u8; 8]),
}

/// A record as framed in a datagram: R-lane records carry their rseq.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Framed {
    pub rseq: Option<u32>,
    pub rec: Record,
}

fn encode_pkts(w: &mut Writer, pkts: &[WmPacket]) {
    for p in pkts {
        w.u16(p.dest);
        w.u8(p.port);
        w.u8(p.prio);
        w.u16(p.data.len() as u16);
        w.bytes(&p.data);
    }
}

fn decode_pkts(r: &mut Reader, n: usize, t: u8) -> WireResult<Vec<WmPacket>> {
    need(n <= MAX_ROUND_PKTS, t, "n_pkts")?;
    let mut v = Vec::with_capacity(n);
    let mut total = 0usize;
    for _ in 0..n {
        let dest = r.u16()?;
        let port = r.u8()?;
        let prio = r.u8()?;
        let len = r.u16()? as usize;
        need(port < NUM_PORTS, t, "port")?;
        need(prio <= 3, t, "prio")?;
        need(len <= MP_DATA_MAX, t, "pkt len")?;
        total += len;
        need(total <= MP_DATA_MAX, t, "round total")?;
        let data = r.bytes(len)?.to_vec();
        v.push(WmPacket {
            dest,
            port,
            prio,
            data,
        });
    }
    Ok(v)
}

/// Popcount-based slot count check for DataSharing payloads.
pub fn ds_slots_ok(bitmap: u16, data_len: u16) -> bool {
    bitmap & !0x00FF == 0
        && data_len >= 1
        && (data_len as usize) * (bitmap.count_ones() as usize) <= DS_DATA_MAX
}

impl Record {
    pub fn rtype(&self) -> u8 {
        match self {
            Record::Nop => rt::NOP,
            Record::AssocReq(_) => rt::ASSOC_REQ,
            Record::AssocResp(_) => rt::ASSOC_RESP,
            Record::Disassoc(_) => rt::DISASSOC,
            Record::ParentState(_) => rt::PARENT_STATE,
            Record::MemberEvent(_) => rt::MEMBER_EVENT,
            Record::WmRound(_) => rt::WM_ROUND,
            Record::WmReply(_) => rt::WM_REPLY,
            Record::DsOpen(_) => rt::DS_OPEN,
            Record::DsClose(_) => rt::DS_CLOSE,
            Record::Welcome(_) => rt::WELCOME,
            Record::Reject(_) => rt::REJECT,
            Record::Bye(_) => rt::BYE,
            Record::SackExt(_) => rt::SACK_EXT,
            Record::DsInput(_) => rt::DS_INPUT,
            Record::DsSet(_) => rt::DS_SET,
            Record::DsAck(_) => rt::DS_ACK,
            Record::PartyInput(_) => rt::PARTY_INPUT,
            Record::Beacon(_) => rt::BEACON,
            Record::Stats(_) => rt::STATS,
            Record::Echo(_) => rt::ECHO,
            Record::PathChallenge(_) => rt::PATH_CHALLENGE,
            Record::PathResponse(_) => rt::PATH_RESPONSE,
        }
    }

    pub fn lane(&self) -> Lane {
        lane_of(self.rtype()).expect("known type")
    }

    pub fn name(&self) -> &'static str {
        match self {
            Record::Nop => "NOP",
            Record::AssocReq(_) => "ASSOC_REQ",
            Record::AssocResp(_) => "ASSOC_RESP",
            Record::Disassoc(_) => "DISASSOC",
            Record::ParentState(_) => "PARENT_STATE",
            Record::MemberEvent(_) => "MEMBER_EVENT",
            Record::WmRound(_) => "WM_ROUND",
            Record::WmReply(_) => "WM_REPLY",
            Record::DsOpen(_) => "DS_OPEN",
            Record::DsClose(_) => "DS_CLOSE",
            Record::Welcome(_) => "WELCOME",
            Record::Reject(_) => "REJECT",
            Record::Bye(_) => "BYE",
            Record::SackExt(_) => "SACK_EXT",
            Record::DsInput(_) => "DS_INPUT",
            Record::DsSet(_) => "DS_SET",
            Record::DsAck(_) => "DS_ACK",
            Record::PartyInput(_) => "PARTY_INPUT",
            Record::Beacon(_) => "BEACON",
            Record::Stats(_) => "STATS",
            Record::Echo(_) => "ECHO",
            Record::PathChallenge(_) => "PATH_CHALLENGE",
            Record::PathResponse(_) => "PATH_RESPONSE",
        }
    }

    pub fn encode_body(&self, w: &mut Writer) {
        match self {
            Record::Nop => {}
            Record::AssocReq(a) => {
                w.u32(a.bss_epoch);
                w.u32(a.assoc_epoch);
                w.u16(a.req_id);
                w.u8(a.child_slot);
                w.u8(0);
                w.bytes(&a.mac);
                w.bytes(&a.ssid);
            }
            Record::AssocResp(a) => {
                w.u32(a.bss_epoch);
                w.u32(a.assoc_epoch);
                w.u16(a.req_id);
                w.u8(a.child_slot);
                w.u8(a.result);
                w.u8(a.aid);
                w.u8(0);
                w.u16(a.parent_max);
                w.u16(a.child_max);
            }
            Record::Disassoc(a) => {
                w.u32(a.bss_epoch);
                w.u32(a.assoc_epoch);
                w.u8(a.aid);
                w.u8(a.origin);
                w.u16(a.reason);
                w.u8(a.child_slot);
                w.u8(0);
            }
            Record::ParentState(p) => {
                w.u32(p.bss_epoch);
                w.u8(p.state);
                w.u8(p.entry_open as u8);
                w.u8(p.max_entry);
                w.u8(0);
                w.u16(p.parent_max);
                w.u16(p.child_max);
                w.bytes(&p.mac);
            }
            Record::MemberEvent(m) => {
                w.u8(m.slot);
                w.u8(m.aid);
                w.u8(m.event);
                w.u8(m.reason);
                w.u16(m.silent_ms);
                w.u16(0);
                w.u32(m.assoc_epoch);
            }
            Record::WmRound(m) => {
                w.u32(m.bss_epoch);
                w.u32(m.assoc_epoch);
                w.u32(m.round);
                w.u8(m.flags);
                w.u8(m.pkts.len() as u8);
                w.u16(0);
                encode_pkts(w, &m.pkts);
            }
            Record::WmReply(m) => {
                w.u32(m.bss_epoch);
                w.u32(m.assoc_epoch);
                w.u32(m.round);
                w.u8(m.aid);
                w.u8(m.pkts.len() as u8);
                w.u16(0);
                encode_pkts(w, &m.pkts);
            }
            Record::DsOpen(d) => {
                w.u32(d.ds_epoch);
                w.u32(d.bss_epoch);
                w.u8(d.port);
                w.u8(d.aid);
                w.u16(d.aid_bitmap);
                w.u16(d.data_len);
                w.u8(d.l);
                w.u8(d.flags);
                w.u32(d.k);
                w.u32(d.j);
            }
            Record::DsClose(d) => {
                w.u32(d.ds_epoch);
                w.u8(d.aid);
                w.u8(d.reason);
                match d.final_n {
                    Some(f) => {
                        w.u16(ds_close_flags::FINAL);
                        w.u32(f);
                    }
                    None => w.u16(0),
                }
            }
            Record::Welcome(x) => {
                w.u16(x.proto);
                w.u8(x.role);
                w.u8(x.slot);
                w.u8(x.mode);
                w.u8(x.max_stations);
                w.u16(0);
                w.u32(x.t_drop_ms);
                w.u32(x.server_flags);
            }
            Record::Reject(x) => {
                w.u8(x.reason);
                w.zeros(3);
            }
            Record::Bye(x) => {
                w.u8(x.reason);
                w.zeros(3);
            }
            Record::SackExt(x) => {
                w.u32(x.base);
                w.u8(x.bits.len() as u8);
                w.u8(0);
                w.bytes(&x.bits);
            }
            Record::DsInput(d) => {
                w.u32(d.ds_epoch);
                w.u32(d.first_i);
                w.u8(d.count);
                w.u8(0);
                w.u16(d.data_len);
                w.bytes(&d.data);
            }
            Record::DsSet(d) => {
                w.u32(d.ds_epoch);
                w.u32(d.n);
                w.u16(d.recv_bitmap);
                w.u16(d.data_len);
                w.bytes(&d.data);
            }
            Record::DsAck(d) => {
                w.u32(d.ds_epoch);
                w.u32(d.next);
                w.u32(d.sack);
            }
            Record::PartyInput(p) => {
                w.u32(p.ds_epoch);
                w.u32(p.first_i);
                w.u8(p.count);
                w.u8(p.nv);
                w.u16(0);
                for k in &p.keys {
                    w.u16(*k);
                }
            }
            Record::Beacon(b) => {
                w.u32(b.bss_epoch);
                w.u32(b.version);
                w.u8(b.flags);
                w.u8(0);
                w.u16(b.pparam.len() as u16);
                w.u16(b.ginfo.len() as u16);
                w.u16(0);
                w.bytes(&b.pparam);
                w.bytes(&b.ginfo);
            }
            Record::Stats(s) => {
                w.u32(s.rtt_us);
                w.u32(s.rttvar_us);
                w.u32(s.loss_ppm);
                w.u8(s.entries.len() as u8);
                w.zeros(3);
                for e in &s.entries {
                    w.u8(e.slot);
                    w.u8(e.aid);
                    w.u8(e.flags);
                    w.u8(0);
                    w.u32(e.rtt_us);
                }
            }
            Record::Echo(e) => {
                w.u32(e.nonce);
                w.u8(e.reply as u8);
                w.zeros(3);
            }
            Record::PathChallenge(d) | Record::PathResponse(d) => w.bytes(d),
        }
    }

    pub fn decode_body(t: u8, body: &[u8]) -> WireResult<Record> {
        let mut r = Reader::new(body, "record");
        let rec = match t {
            rt::NOP => Record::Nop,
            rt::ASSOC_REQ => {
                let bss_epoch = r.u32()?;
                let assoc_epoch = r.u32()?;
                let req_id = r.u16()?;
                let child_slot = r.u8()?;
                zero8(r.u8()?, t)?;
                let mac = r.arr::<6>()?;
                let ssid = r.arr::<SSID_LEN>()?;
                need(slot_ok(child_slot) || child_slot == NO_SLOT, t, "child_slot")?;
                Record::AssocReq(AssocReq {
                    bss_epoch,
                    assoc_epoch,
                    req_id,
                    child_slot,
                    mac,
                    ssid,
                })
            }
            rt::ASSOC_RESP => {
                let bss_epoch = r.u32()?;
                let assoc_epoch = r.u32()?;
                let req_id = r.u16()?;
                let child_slot = r.u8()?;
                let result = r.u8()?;
                let aid = r.u8()?;
                zero8(r.u8()?, t)?;
                let parent_max = r.u16()?;
                let child_max = r.u16()?;
                need(slot_ok(child_slot), t, "child_slot")?;
                need(result <= 7, t, "result")?;
                need(aid_ok(aid), t, "aid")?;
                need(parent_max as usize <= MP_DATA_MAX, t, "parent_max")?;
                need(child_max as usize <= MP_DATA_MAX, t, "child_max")?;
                Record::AssocResp(AssocResp {
                    bss_epoch,
                    assoc_epoch,
                    req_id,
                    child_slot,
                    result,
                    aid,
                    parent_max,
                    child_max,
                })
            }
            rt::DISASSOC => {
                let bss_epoch = r.u32()?;
                let assoc_epoch = r.u32()?;
                let aid = r.u8()?;
                let origin = r.u8()?;
                let reason = r.u16()?;
                let child_slot = r.u8()?;
                zero8(r.u8()?, t)?;
                need(aid_ok(aid), t, "aid")?;
                need(origin <= 3, t, "origin")?;
                need(slot_ok(child_slot) || child_slot == NO_SLOT, t, "child_slot")?;
                Record::Disassoc(Disassoc {
                    bss_epoch,
                    assoc_epoch,
                    aid,
                    origin,
                    reason,
                    child_slot,
                })
            }
            rt::PARENT_STATE => {
                let bss_epoch = r.u32()?;
                let state = r.u8()?;
                let entry_open = r.u8()?;
                let max_entry = r.u8()?;
                zero8(r.u8()?, t)?;
                let parent_max = r.u16()?;
                let child_max = r.u16()?;
                let mac = r.arr::<6>()?;
                need((1..=7).contains(&state), t, "state")?;
                need(entry_open <= 1, t, "entry_open")?;
                need(max_entry <= MAX_AID, t, "max_entry")?;
                need(parent_max as usize <= MP_DATA_MAX, t, "parent_max")?;
                need(child_max as usize <= MP_DATA_MAX, t, "child_max")?;
                Record::ParentState(ParentState {
                    bss_epoch,
                    state,
                    entry_open: entry_open == 1,
                    max_entry,
                    parent_max,
                    child_max,
                    mac,
                })
            }
            rt::MEMBER_EVENT => {
                let slot = r.u8()?;
                let aid = r.u8()?;
                let event = r.u8()?;
                let reason = r.u8()?;
                let silent_ms = r.u16()?;
                zero16(r.u16()?, t)?;
                let assoc_epoch = r.u32()?;
                need(slot_ok(slot), t, "slot")?;
                need(aid_ok(aid) || aid == NO_AID, t, "aid")?;
                need((1..=5).contains(&event), t, "event")?;
                Record::MemberEvent(MemberEvent {
                    slot,
                    aid,
                    event,
                    reason,
                    silent_ms,
                    assoc_epoch,
                })
            }
            rt::WM_ROUND => {
                let bss_epoch = r.u32()?;
                let assoc_epoch = r.u32()?;
                let round = r.u32()?;
                let flags = r.u8()?;
                let n = r.u8()? as usize;
                zero16(r.u16()?, t)?;
                zero8(flags, t)?;
                let pkts = decode_pkts(&mut r, n, t)?;
                Record::WmRound(WmRound {
                    bss_epoch,
                    assoc_epoch,
                    round,
                    flags,
                    pkts,
                })
            }
            rt::WM_REPLY => {
                let bss_epoch = r.u32()?;
                let assoc_epoch = r.u32()?;
                let round = r.u32()?;
                let aid = r.u8()?;
                let n = r.u8()? as usize;
                zero16(r.u16()?, t)?;
                need(aid_ok(aid), t, "aid")?;
                let pkts = decode_pkts(&mut r, n, t)?;
                Record::WmReply(WmReply {
                    bss_epoch,
                    assoc_epoch,
                    round,
                    aid,
                    pkts,
                })
            }
            rt::DS_OPEN => {
                let ds_epoch = r.u32()?;
                let bss_epoch = r.u32()?;
                let port = r.u8()?;
                let aid = r.u8()?;
                let aid_bitmap = r.u16()?;
                let data_len = r.u16()?;
                let l = r.u8()?;
                let flags = r.u8()?;
                let k = r.u32()?;
                let j = r.u32()?;
                need(flags & !ds_open_flags::KNOWN == 0, t, "flags")?;
                need(port < NUM_PORTS, t, "port")?;
                need(aid_ok(aid), t, "aid")?;
                need(
                    ds_slots_ok(aid_bitmap | (1 << aid), data_len),
                    t,
                    "aid_bitmap/data_len",
                )?;
                need(l <= 16, t, "l")?;
                Record::DsOpen(DsOpen {
                    ds_epoch,
                    bss_epoch,
                    port,
                    aid,
                    aid_bitmap,
                    data_len,
                    l,
                    flags,
                    k,
                    j,
                })
            }
            rt::DS_CLOSE => {
                let ds_epoch = r.u32()?;
                let aid = r.u8()?;
                let reason = r.u8()?;
                let flags = r.u16()?;
                need(flags & !ds_close_flags::KNOWN == 0, t, "flags")?;
                let final_n = if flags & ds_close_flags::FINAL != 0 { Some(r.u32()?) } else { None };
                need(aid_ok(aid), t, "aid")?;
                need(reason <= 7, t, "reason")?;
                Record::DsClose(DsClose {
                    ds_epoch,
                    aid,
                    reason,
                    final_n,
                })
            }
            rt::WELCOME => {
                let proto = r.u16()?;
                let role = r.u8()?;
                let slot = r.u8()?;
                let mode = r.u8()?;
                let max_stations = r.u8()?;
                zero16(r.u16()?, t)?;
                let t_drop_ms = r.u32()?;
                let server_flags = r.u32()?;
                need(role <= 1, t, "role")?;
                need(slot_ok(slot), t, "slot")?;
                need(mode <= 1, t, "mode")?;
                need(
                    (1..=MAX_STATIONS as u8).contains(&max_stations),
                    t,
                    "max_stations",
                )?;
                Record::Welcome(Welcome {
                    proto,
                    role,
                    slot,
                    mode,
                    max_stations,
                    t_drop_ms,
                    server_flags,
                })
            }
            rt::REJECT | rt::BYE => {
                let reason = r.u8()?;
                zero8(r.u8()?, t)?;
                zero16(r.u16()?, t)?;
                need(reason <= 15, t, "reason")?;
                if t == rt::REJECT {
                    Record::Reject(Reject { reason })
                } else {
                    Record::Bye(Bye { reason })
                }
            }
            rt::SACK_EXT => {
                let base = r.u32()?;
                let n = r.u8()? as usize;
                zero8(r.u8()?, t)?;
                need((1..=SACK_EXT_MAX_BYTES).contains(&n), t, "nbytes")?;
                let bits = r.bytes(n)?.to_vec();
                need(bits[n - 1] != 0, t, "trailing zero byte")?;
                Record::SackExt(SackExt { base, bits })
            }
            rt::DS_INPUT => {
                let ds_epoch = r.u32()?;
                let first_i = r.u32()?;
                let count = r.u8()?;
                zero8(r.u8()?, t)?;
                let data_len = r.u16()?;
                need(count >= 1, t, "count")?;
                need(
                    data_len >= 1 && data_len as usize <= DS_DATA_MAX,
                    t,
                    "data_len",
                )?;
                need(first_i.checked_add(count as u32 - 1).is_some(), t, "first_i")?;
                let n = count as usize * data_len as usize;
                need(n <= MAX_PAYLOAD, t, "size")?;
                let data = r.bytes(n)?.to_vec();
                Record::DsInput(DsInput {
                    ds_epoch,
                    first_i,
                    count,
                    data_len,
                    data,
                })
            }
            rt::DS_SET => {
                let ds_epoch = r.u32()?;
                let n = r.u32()?;
                let recv_bitmap = r.u16()?;
                let data_len = r.u16()?;
                need(ds_slots_ok(recv_bitmap, data_len), t, "bitmap/data_len")?;
                let sz = recv_bitmap.count_ones() as usize * data_len as usize;
                let data = r.bytes(sz)?.to_vec();
                Record::DsSet(DsSet {
                    ds_epoch,
                    n,
                    recv_bitmap,
                    data_len,
                    data,
                })
            }
            rt::DS_ACK => Record::DsAck(DsAck {
                ds_epoch: r.u32()?,
                next: r.u32()?,
                sack: r.u32()?,
            }),
            rt::PARTY_INPUT => {
                let ds_epoch = r.u32()?;
                let first_i = r.u32()?;
                let count = r.u8()?;
                let nv = r.u8()?;
                zero16(r.u16()?, t)?;
                need(count >= 1, t, "count")?;
                need((1..=PARTY_NV_MAX).contains(&nv), t, "nv")?;
                need(first_i.checked_add(count as u32 - 1).is_some(), t, "first_i")?;
                let n = count as usize * nv as usize;
                let mut keys = Vec::with_capacity(n);
                for _ in 0..n {
                    let k = r.u16()?;
                    need(k & !PARTY_KEY_MASK == 0, t, "key bits")?;
                    keys.push(k);
                }
                Record::PartyInput(PartyInput {
                    ds_epoch,
                    first_i,
                    count,
                    nv,
                    keys,
                })
            }
            rt::BEACON => {
                let bss_epoch = r.u32()?;
                let version = r.u32()?;
                let flags = r.u8()?;
                zero8(r.u8()?, t)?;
                let pl = r.u16()? as usize;
                let gl = r.u16()? as usize;
                zero16(r.u16()?, t)?;
                need(flags <= 3, t, "flags")?;
                need(pl <= PPARAM_MAX, t, "pparam_len")?;
                need(gl <= GINFO_MAX, t, "ginfo_len")?;
                let pparam = r.bytes(pl)?.to_vec();
                let ginfo = r.bytes(gl)?.to_vec();
                Record::Beacon(Beacon {
                    bss_epoch,
                    version,
                    flags,
                    pparam,
                    ginfo,
                })
            }
            rt::STATS => {
                let rtt_us = r.u32()?;
                let rttvar_us = r.u32()?;
                let loss_ppm = r.u32()?;
                let n = r.u8()? as usize;
                zero8(r.u8()?, t)?;
                zero16(r.u16()?, t)?;
                need(n <= MAX_STATIONS, t, "n")?;
                let mut entries = Vec::with_capacity(n);
                for _ in 0..n {
                    let slot = r.u8()?;
                    let aid = r.u8()?;
                    let flags = r.u8()?;
                    zero8(r.u8()?, t)?;
                    let rtt_us = r.u32()?;
                    need(slot_ok(slot), t, "slot")?;
                    need(aid_ok(aid) || aid == NO_AID, t, "aid")?;
                    entries.push(StatsEntry {
                        slot,
                        aid,
                        flags,
                        rtt_us,
                    });
                }
                Record::Stats(Stats {
                    rtt_us,
                    rttvar_us,
                    loss_ppm,
                    entries,
                })
            }
            rt::ECHO => {
                let nonce = r.u32()?;
                let flags = r.u8()?;
                zero8(r.u8()?, t)?;
                zero16(r.u16()?, t)?;
                need(flags <= 1, t, "flags")?;
                Record::Echo(Echo {
                    nonce,
                    reply: flags == 1,
                })
            }
            rt::PATH_CHALLENGE => Record::PathChallenge(r.arr::<8>()?),
            rt::PATH_RESPONSE => Record::PathResponse(r.arr::<8>()?),
            other => return Err(WireError::UnknownRecord(other)),
        };
        if r.remaining() != 0 {
            return Err(WireError::BadLength(t));
        }
        Ok(rec)
    }
}

/// Encode one framed record: type u8, len u16, [rseq u32 for R lane], body.
pub fn encode_framed(rseq: Option<u32>, rec: &Record) -> Vec<u8> {
    let mut w = Writer::new();
    encode_framed_into(&mut w, rseq, rec);
    w.buf
}

pub fn encode_framed_into(w: &mut Writer, rseq: Option<u32>, rec: &Record) {
    let t = rec.rtype();
    let lane = rec.lane();
    assert_eq!(lane == Lane::R, rseq.is_some(), "rseq iff R lane");
    w.u8(t);
    let len_pos = w.buf.len();
    w.u16(0);
    if let Some(s) = rseq {
        w.u32(s);
    }
    let body_start = w.buf.len();
    rec.encode_body(w);
    let body_len = w.buf.len() - body_start;
    assert!(body_len <= u16::MAX as usize);
    w.buf[len_pos..len_pos + 2].copy_from_slice(&(body_len as u16).to_le_bytes());
}

/// Parse all records of a DATA payload. Fails on the first malformed record
/// (the whole datagram is then dropped).
pub fn parse_records(payload: &[u8]) -> WireResult<Vec<Framed>> {
    let mut out = Vec::new();
    let mut r = Reader::new(payload, "frame");
    while r.remaining() > 0 {
        let t = r.u8()?;
        let lane = lane_of(t).ok_or(WireError::UnknownRecord(t))?;
        let len = r.u16()? as usize;
        let rseq = if lane == Lane::R { Some(r.u32()?) } else { None };
        let framed = 3 + if rseq.is_some() { 4 } else { 0 } + len;
        if framed > MAX_RECORD {
            return Err(WireError::BadLength(t));
        }
        let body = r.bytes(len)?;
        let rec = Record::decode_body(t, body)?;
        out.push(Framed { rseq, rec });
    }
    Ok(out)
}

/// Builds one DATA datagram: header, then framed records while they fit,
/// then the tag.
pub struct DatagramBuilder {
    w: Writer,
    cap: usize,
}

impl DatagramBuilder {
    pub fn new(h: &Header) -> Self {
        Self::with_cap(h, MAX_DATAGRAM)
    }

    /// Builder whose finished datagram will be at most `cap` bytes
    /// (used for the anti-amplification limit). `cap` is clamped to
    /// [HEADER_LEN + TAG_LEN, MAX_DATAGRAM].
    pub fn with_cap(h: &Header, cap: usize) -> Self {
        let mut w = Writer::with(Vec::with_capacity(MAX_DATAGRAM));
        h.encode(&mut w);
        DatagramBuilder {
            w,
            cap: cap.clamp(HEADER_LEN + TAG_LEN, MAX_DATAGRAM),
        }
    }

    /// Bytes still available for records.
    pub fn remaining(&self) -> usize {
        self.cap - TAG_LEN - self.w.buf.len()
    }

    pub fn len(&self) -> usize {
        self.w.buf.len() + TAG_LEN
    }

    pub fn is_empty(&self) -> bool {
        self.w.buf.len() == HEADER_LEN
    }

    /// Append an already framed record if it fits.
    pub fn push(&mut self, framed: &[u8]) -> bool {
        if framed.len() > self.remaining() {
            return false;
        }
        self.w.bytes(framed);
        true
    }

    pub fn finish(self, key: &super::crypto::LaneKey) -> Vec<u8> {
        let mut buf = self.w.buf;
        key.seal_datagram(&mut buf);
        buf
    }
}

/// Build a HELLO datagram (exactly 256 bytes).
pub fn build_hello(h: &Header, hello: &Hello, key: &super::crypto::LaneKey) -> Vec<u8> {
    assert_eq!(h.kind, KIND_HELLO);
    let mut w = Writer::with(Vec::with_capacity(HELLO_LEN));
    h.encode(&mut w);
    hello.encode_body(&mut w);
    let mut buf = w.buf;
    key.seal_datagram(&mut buf);
    debug_assert_eq!(buf.len(), HELLO_LEN);
    buf
}

/// Re-encode records and header exactly (used by tests/fuzz to check that
/// the encoding is canonical).
pub fn reencode_payload(frames: &[Framed]) -> Vec<u8> {
    let mut w = Writer::new();
    for f in frames {
        encode_framed_into(&mut w, f.rseq, &f.rec);
    }
    w.buf
}
