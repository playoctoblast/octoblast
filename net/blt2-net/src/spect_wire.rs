//! SEY-5: the spectator lane's bytes, in one place (frozen protocol
//! `docs/v31/SEY_PROTOCOL.md` on `w9/sey4`, §5 and §14; adapted to v3.5).
//!
//! Everything a spectator datagram carries that the members' wire does not
//! is encoded and decoded here, and nowhere else:
//! - the spectator HELLO (B2W/2 HELLO with flags = [`HELLO_FLAG_SPECTATOR`],
//!   mac zero, build_hash = the room's watch8, §5.1);
//! - WELCOME role 2 (`ROLE_SPECTATOR`) with `SERVER_FLAG_SPECTATE`, REJECT
//!   `REJECT_FULL` (§5.2): the members' record layouts with new values;
//! - the six R-lane records SPEC_REQ, SPEC_OPEN, SPEC_SETUP, SPEC_SETS,
//!   SPEC_EVENT, SPEC_ASSOC (§5.3); 3.6 DURUM-ROLE: SPEC_SEED (0x10, `crate::seed_wire`)
//!   travels only on a session whose ticket has a seed role (WELCOME `SERVER_FLAG_SEED`;
//!   the relay's `--seed on`); every other session refuses it as before;
//! - the record framing of a spectator datagram in both directions
//!   ([`parse_uplink`], [`parse_downlink`], [`frame_r`]).
//!
//! Datagram protection is the members' [`crate::transport::Link`]
//! (header, replay window) plus [`hello_datagram`] here. SEC-3 (3.5, B2W/3):
//! the link seals every payload with ChaCha20-Poly1305 (16-byte tag; the
//! HELLO's first 20 body bytes stay clear for the ticket lookup), so the
//! spectator lane's records travel encrypted; their bytes are unchanged.
//!
//! The members' decoder (`proto::wire::Record`) is not touched: it still
//! rejects the new record types, a non-zero HELLO flags field and WELCOME
//! role 2, so a member session can never carry spectator bytes and a frozen
//! 3.1 client can never bind as a spectator.

use crate::proto::crypto::LaneKey;
use crate::proto::wire::*;

/// HELLO flags (offset 38) of a spectator; bits 1-15 are zero.
pub const HELLO_FLAG_SPECTATOR: u16 = 0x0001;
/// WELCOME role of a spectator (members: 0 parent, 1 child).
pub const ROLE_SPECTATOR: u8 = 2;
/// WELCOME server_flags bit of a spectator session (bit 0 PARTY is never
/// set for one).
pub const SERVER_FLAG_SPECTATE: u32 = 0x0000_0002;
/// Reserved for the seed path (§11.3); never set in 3.5.
pub const SERVER_FLAG_SEED_RESERVED: u32 = 0x0000_0004;
/// 3.6 DURUM-ROLE: the WELCOME of a session whose ticket has a seed role (the match parent's uploader, a newcomer that
/// asked for the state) sets this bit next to SPECTATE; SPEC_SEED records flow on that session only. A 3.5 client never
/// gets such a ticket, so its WELCOME is the one it always decoded.
pub const SERVER_FLAG_SEED: u32 = SERVER_FLAG_SEED_RESERVED;
/// REJECT reason of the spectator caps (sent only to spectator HELLOs).
pub const REJECT_FULL: u8 = 8;

/// Spectator R-lane record types (§5.3, §14).
pub mod srt {
    pub const SPEC_REQ: u8 = 0x0A;
    pub const SPEC_OPEN: u8 = 0x0B;
    pub const SPEC_SETUP: u8 = 0x0C;
    pub const SPEC_SETS: u8 = 0x0D;
    pub const SPEC_EVENT: u8 = 0x0E;
    pub const SPEC_ASSOC: u8 = 0x0F;
    /// Reserved for the seed path: never sent, rejected like an unknown type.
    pub const SPEC_SEED_RESERVED: u8 = 0x10;
    /// REJOIN-1 (`docs/v35/REJOIN-1.md`): a returning station at the live edge asks for its seat (R lane, uplink).
    pub const REJOIN_READY: u8 = 0x11;
    /// REJOIN-1: a returning station's DS keys for a run of sets (U lane, uplink; every datagram repeats the newest).
    pub const REJOIN_KEYS: u8 = 0x68;
    /// BOT-1 (`docs/v35/BOT-1.md`): a newcomer at the live edge asks for a computer player's seat (R lane, uplink).
    pub const TAKE_READY: u8 = 0x12;
}

/// BOT-1 (`docs/v35/BOT-1.md`): the `aid` of the lobby's `RelayCmd::AddRejoiner` for a newcomer's ticket (no seat yet;
/// its TAKE_READY gets one).
pub const TAKE_AID: u8 = 0xFE;
/// BOT-1: `RelayEvent::SpectState.state` when a newcomer's seat became a human seat (the parent's flag2 names it).
pub const TAKEN_STATE: [&str; 8] = ["taken0", "taken1", "taken2", "taken3", "taken4", "taken5", "taken6", "taken7"];
/// 3.7 N-DONUS (H-424): `RelayEvent::SpectState.state` when the relay gave a returning station its seat back (REJOIN_LIVE): the lobby
/// shows that seat connected (with the session's round trip) until the session's "gone".
pub const LIVE_STATE: &str = "live";

/// REJOIN-1: keys per REJOIN_KEYS record at most.
pub const REJOIN_KEYS_MAX: usize = 16;
/// 3.7 M-DONUS (RJ-TOUCH, H-102): a REJOIN_KEYS record whose `ds_epoch` is the room's ds_epoch with this bit set carries the
/// returning station's DS touch for the run instead of its keys: one u16 per set, [`crate::dsseq::REJOIN_TOUCH_NONE`] or the
/// bottom-screen point `x | y << 8`. ds_epoch is a small counter (DS_OPEN), so the bit never names a real session; a 3.6
/// relay (and the 3.6 C++ lansrv) drops a REJOIN_KEYS record of another ds_epoch without a word, so a 3.7 app sends it to
/// every relay and only a 3.7 relay puts the touch into the seat's records.
pub const REJOIN_TOUCH_TAG: u32 = 0x8000_0000;
/// REJOIN-1: REJOIN_REFUSED reasons (SPEC_EVENT `reason`).
pub mod rejoin_refused {
    /// the seat is not a statue (its player is live again, or the seat was never this ticket's)
    pub const NOT_STATUE: u8 = 1;
    /// no running session of this room (the match ended), or another session
    pub const NO_SESSION: u8 = 2;
    /// another returning station drives the seat
    pub const TAKEN: u8 = 3;
    /// the relay does not take returns, or this ticket is not a returning station's
    pub const OFF: u8 = 4;
    /// BOT-1: no computer player's seat is free for a newcomer (all taken, or none in the match)
    pub const NO_SEAT: u8 = 5;
    /// BOT-1: the match parent is a host statue (host migration): no seat is handed over
    pub const HOST_GONE: u8 = 6;
}

pub const SPECT_PER_ROOM: usize = 8;
pub const SPECT_PER_SERVER: usize = 32;
pub const CHUNK_SETS: u32 = 600;
pub const BATCH_MS: u16 = 100;
pub const BATCH_US: u64 = BATCH_MS as u64 * 1000;
pub const BATCH_SOFT_MAX: usize = 448;
/// SPEC_SETS data at most: MAX_RECORD 1083 - framing 7 - head 24.
pub const SETS_DATA_MAX: usize = MAX_RECORD - 7 - SETS_HEAD;
pub const SETS_HEAD: usize = 24;
pub const SETUP_BYTES: usize = 0x128;
pub const ASSOC_ENTRY_BYTES: usize = 36;
pub const ASSOC_TABLE_BYTES: usize = 8 + 8 * ASSOC_ENTRY_BYTES;
/// Catch-up records only while queued + unacked spectator bytes are below this.
pub const SPECT_INFLIGHT_MAX: usize = 256 << 10;
/// Above this queued + unacked the spectator is not acking: BYE QUEUE_CAP.
pub const SPECT_QUEUE_CAP: usize = 512 << 10;
pub const CATCHUP_BYTES_PER_S: u64 = 128 << 10;
pub const CATCHUP_BYTES_PER_S_RELAY: u64 = 1 << 20;
/// Store caps (§6; SEY-6 owns the chunk store, these are its bounds).
pub const STORE_ROOM_MAX: usize = 16 << 20;
pub const STORE_RELAY_MAX: usize = 64 << 20;

/// SPLR v1 (SEY-6). The SEY-5 stand-in codec is [`CODEC_VERBATIM_STANDIN`].
pub const CODEC_SPLR1: u8 = 1;
/// SEY-5 stand-in until SEY-6 plugs SPLR v1 in (`crate::spect_codec`): each
/// set as `u32 n | u16 bitmap | u16 data_len | data`. Never offered by a
/// product app; a 3.5 spectator refuses it.
pub const CODEC_VERBATIM_STANDIN: u8 = 0;

pub mod req_flags {
    pub const FROM_START: u8 = 0x01;
    pub const NEXT_SESSION: u8 = 0x02;
    /// Reserved (seed path): must be 0.
    pub const SEED_OK_RESERVED: u8 = 0x04;
}
pub mod open_flags {
    pub const RESUME: u8 = 0x01;
    /// Reserved (seed path): must be 0.
    pub const SEED_AVAIL_RESERVED: u8 = 0x02;
}
pub mod host_engine {
    pub const JIT_A64: u8 = 0;
    pub const INTERP: u8 = 0x01;
    pub const JIT_X64: u8 = 0x02;
    pub fn valid(v: u8) -> bool {
        v <= 2
    }
}
pub mod sets_flags {
    pub const CHUNK_START: u8 = 0x01;
    pub const CHUNK_END: u8 = 0x02;
}
pub mod ev {
    pub const CLOSE: u8 = 1;
    pub const JOIN: u8 = 2;
    pub const LEFT: u8 = 3;
    pub const K1: u8 = 4;
    pub const HOST_STATUE: u8 = 5;
    pub const PARENT_LOST: u8 = 6;
    pub const ROOM_END: u8 = 7;
    pub const NO_HISTORY: u8 = 8;
    /// REJOIN-1: to the returning station only: its seat `aid` takes its keys from set `n` (S) on
    pub const REJOIN_LIVE: u8 = 9;
    /// REJOIN-1: to the returning station only: its REJOIN_READY was refused (`reason`: [`super::rejoin_refused`])
    pub const REJOIN_REFUSED: u8 = 10;
    pub const NO_AID: u8 = 0xFF;
}
pub mod table_kind {
    pub const LOBBY: u8 = 1;
    pub const MATCH: u8 = 2;
}

fn bad(t: u8, what: &'static str) -> WireError {
    WireError::BadField(t, what)
}
fn need(c: bool, t: u8, what: &'static str) -> WireResult<()> {
    if c {
        Ok(())
    } else {
        Err(bad(t, what))
    }
}

// ------------------------------------------------------------------ records

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecReq {
    pub flags: u8,
    pub codecs: u8,
    pub resume_epoch: u32,
    pub resume_n: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecOpen {
    pub ds_epoch: u32,
    pub bss_epoch: u32,
    pub port: u8,
    pub l: u8,
    pub aid_bitmap: u16,
    pub data_len: u16,
    pub ds_flags: u8,
    pub host_engine: u8,
    pub spec_flags: u8,
    pub codec: u8,
    pub first_n: u32,
    pub live_n: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecSetup {
    pub ds_epoch: u32,
    pub at_n: u32,
    pub block: Vec<u8>,
}

/// One association table (§5.3 SPEC_ASSOC): `entries[a] = (mac, info)`.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AssocTable {
    pub bss_epoch: u32,
    pub aid_mask: u8,
    pub kind: u8,
    pub entries: [([u8; 6], [u8; 30]); 8],
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecAssoc {
    pub ds_epoch: u32,
    pub at_n: u32,
    /// table 0 = MATCH, table 1 (when known) = LOBBY
    pub tables: Vec<AssocTable>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecSets {
    pub ds_epoch: u32,
    pub first_n: u32,
    pub count: u16,
    pub flags: u8,
    pub codec: u8,
    pub t_us: u64,
    pub live_n: u32,
    pub data: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpecEvent {
    pub ds_epoch: u32,
    pub n: u32,
    pub kind: u8,
    pub aid: u8,
    pub reason: u8,
    pub arg: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SpectRecord {
    Req(SpecReq),
    Open(SpecOpen),
    Setup(SpecSetup),
    Sets(SpecSets),
    Event(SpecEvent),
    Assoc(SpecAssoc),
}

impl SpectRecord {
    pub fn rtype(&self) -> u8 {
        match self {
            SpectRecord::Req(_) => srt::SPEC_REQ,
            SpectRecord::Open(_) => srt::SPEC_OPEN,
            SpectRecord::Setup(_) => srt::SPEC_SETUP,
            SpectRecord::Sets(_) => srt::SPEC_SETS,
            SpectRecord::Event(_) => srt::SPEC_EVENT,
            SpectRecord::Assoc(_) => srt::SPEC_ASSOC,
        }
    }

    pub fn encode_body(&self) -> Vec<u8> {
        let mut w = Writer::new();
        match self {
            SpectRecord::Req(x) => {
                w.u8(x.flags);
                w.u8(x.codecs);
                w.u16(0);
                w.u32(x.resume_epoch);
                w.u32(x.resume_n);
            }
            SpectRecord::Open(x) => {
                w.u32(x.ds_epoch);
                w.u32(x.bss_epoch);
                w.u8(x.port);
                w.u8(x.l);
                w.u16(x.aid_bitmap);
                w.u16(x.data_len);
                w.u8(x.ds_flags);
                w.u8(x.host_engine);
                w.u8(x.spec_flags);
                w.u8(x.codec);
                w.u16(CHUNK_SETS as u16);
                w.u16(BATCH_MS);
                w.u16(0);
                w.u32(x.first_n);
                w.u32(x.live_n);
            }
            SpectRecord::Setup(x) => {
                w.u32(x.ds_epoch);
                w.u32(x.at_n);
                w.u16(x.block.len() as u16);
                w.u16(0);
                w.bytes(&x.block);
            }
            SpectRecord::Assoc(x) => {
                w.u32(x.ds_epoch);
                w.u32(x.at_n);
                w.u8(x.tables.len() as u8);
                w.u8(0);
                w.u16(0);
                for t in &x.tables {
                    encode_table(&mut w, t);
                }
            }
            SpectRecord::Sets(x) => {
                w.u32(x.ds_epoch);
                w.u32(x.first_n);
                w.u16(x.count);
                w.u8(x.flags);
                w.u8(x.codec);
                w.u64(x.t_us);
                w.u32(x.live_n);
                w.bytes(&x.data);
            }
            SpectRecord::Event(x) => {
                w.u32(x.ds_epoch);
                w.u32(x.n);
                w.u8(x.kind);
                w.u8(x.aid);
                w.u8(x.reason);
                w.u8(0);
                w.u32(x.arg);
            }
        }
        w.buf
    }

    /// The strict decoder (§5.3: reserved fields zero, the body consumed
    /// exactly, every field in range).
    pub fn decode_body(t: u8, body: &[u8]) -> WireResult<SpectRecord> {
        let mut r = Reader::new(body, "spect record");
        let rec = match t {
            srt::SPEC_REQ => {
                let flags = r.u8()?;
                let codecs = r.u8()?;
                let res = r.u16()?;
                let resume_epoch = r.u32()?;
                let resume_n = r.u32()?;
                need(res == 0, t, "reserved")?;
                let mode = flags & (req_flags::FROM_START | req_flags::NEXT_SESSION);
                need(mode == req_flags::FROM_START || mode == req_flags::NEXT_SESSION, t, "flags mode")?;
                need(flags & !(req_flags::FROM_START | req_flags::NEXT_SESSION) == 0, t, "flags reserved")?;
                need(codecs == 0x01, t, "codecs")?;
                need(resume_epoch != 0 || resume_n == 0, t, "resume_n without epoch")?;
                need(resume_epoch == 0 || mode == req_flags::FROM_START, t, "resume without FROM_START")?;
                SpectRecord::Req(SpecReq { flags, codecs, resume_epoch, resume_n })
            }
            srt::SPEC_OPEN => {
                let x = SpecOpen {
                    ds_epoch: r.u32()?,
                    bss_epoch: r.u32()?,
                    port: r.u8()?,
                    l: r.u8()?,
                    aid_bitmap: r.u16()?,
                    data_len: r.u16()?,
                    ds_flags: r.u8()?,
                    host_engine: r.u8()?,
                    spec_flags: r.u8()?,
                    codec: r.u8()?,
                    first_n: 0,
                    live_n: 0,
                };
                let chunk = r.u16()?;
                let batch = r.u16()?;
                let res = r.u16()?;
                let first_n = r.u32()?;
                let live_n = r.u32()?;
                need(x.port < NUM_PORTS, t, "port")?;
                need((1..=16).contains(&x.l), t, "l")?;
                need(x.aid_bitmap & 1 == 1 && ds_slots_ok(x.aid_bitmap, x.data_len), t, "bitmap/data_len")?;
                need(x.ds_flags & !ds_open_flags::KNOWN == 0, t, "ds_flags")?;
                need(host_engine::valid(x.host_engine), t, "host_engine")?;
                need(x.spec_flags & !open_flags::RESUME == 0, t, "spec_flags")?;
                need((x.spec_flags & open_flags::RESUME != 0) == (first_n > 0), t, "resume flag")?;
                need(x.codec == CODEC_SPLR1 || x.codec == CODEC_VERBATIM_STANDIN, t, "codec")?;
                need(chunk == CHUNK_SETS as u16 && batch == BATCH_MS && res == 0, t, "constants")?;
                need(first_n % CHUNK_SETS == 0, t, "first_n")?;
                need(live_n.wrapping_add(1) >= first_n, t, "live_n")?;
                SpectRecord::Open(SpecOpen { first_n, live_n, ..x })
            }
            srt::SPEC_SETUP => {
                let ds_epoch = r.u32()?;
                let at_n = r.u32()?;
                let len = r.u16()? as usize;
                let res = r.u16()?;
                need(len == SETUP_BYTES && res == 0, t, "len")?;
                let block = r.bytes(len)?.to_vec();
                SpectRecord::Setup(SpecSetup { ds_epoch, at_n, block })
            }
            srt::SPEC_ASSOC => {
                let ds_epoch = r.u32()?;
                let at_n = r.u32()?;
                let ntab = r.u8()?;
                let r1 = r.u8()?;
                let r2 = r.u16()?;
                need((1..=2).contains(&ntab) && r1 == 0 && r2 == 0, t, "ntab")?;
                let mut tables = Vec::new();
                for i in 0..ntab {
                    let tab = decode_table(&mut r, t)?;
                    let want = if i == 0 { table_kind::MATCH } else { table_kind::LOBBY };
                    need(tab.kind == want, t, "table kind")?;
                    tables.push(tab);
                }
                SpectRecord::Assoc(SpecAssoc { ds_epoch, at_n, tables })
            }
            srt::SPEC_SETS => {
                let ds_epoch = r.u32()?;
                let first_n = r.u32()?;
                let count = r.u16()?;
                let flags = r.u8()?;
                let codec = r.u8()?;
                let t_us = r.u64()?;
                let live_n = r.u32()?;
                let data = r.rest().to_vec();
                let off = first_n % CHUNK_SETS;
                need((1..=CHUNK_SETS as u16).contains(&count) && off + count as u32 <= CHUNK_SETS, t, "count")?;
                need(flags & !(sets_flags::CHUNK_START | sets_flags::CHUNK_END) == 0, t, "flags")?;
                need(flags & sets_flags::CHUNK_START == 0 || off == 0, t, "chunk start")?;
                need((flags & sets_flags::CHUNK_END != 0) == ((off + count as u32) % CHUNK_SETS == 0), t, "chunk end")?;
                need(codec == CODEC_SPLR1 || codec == CODEC_VERBATIM_STANDIN, t, "codec")?;
                need(live_n.wrapping_add(1) >= first_n.wrapping_add(count as u32), t, "live_n")?;
                need(!data.is_empty() && data.len() <= SETS_DATA_MAX, t, "data")?;
                SpectRecord::Sets(SpecSets { ds_epoch, first_n, count, flags, codec, t_us, live_n, data })
            }
            srt::SPEC_EVENT => {
                let x = SpecEvent {
                    ds_epoch: r.u32()?,
                    n: r.u32()?,
                    kind: r.u8()?,
                    aid: r.u8()?,
                    reason: r.u8()?,
                    arg: 0,
                };
                let res = r.u8()?;
                let arg = r.u32()?;
                need(res == 0, t, "reserved")?;
                event_ok(&SpecEvent { arg, ..x.clone() }).map_err(|w| bad(t, w))?;
                SpectRecord::Event(SpecEvent { arg, ..x })
            }
            other => return Err(WireError::UnknownRecord(other)),
        };
        if r.remaining() != 0 {
            return Err(WireError::BadLength(t));
        }
        Ok(rec)
    }
}

/// §5.3 SPEC_EVENT table: the fields each kind allows.
fn event_ok(e: &SpecEvent) -> Result<(), &'static str> {
    let child = (1..=MAX_AID).contains(&e.aid);
    let ok = match e.kind {
        ev::CLOSE => e.aid == ev::NO_AID && e.reason <= ds_close_reason::RESET && e.arg == 0,
        ev::JOIN => e.aid <= MAX_AID && e.reason == 0,
        ev::LEFT => child && e.reason <= disassoc_origin::RELAY_RESET && e.arg == 0,
        ev::K1 => child && e.reason == 0 && e.arg == 0,
        ev::HOST_STATUE | ev::PARENT_LOST => e.aid == 0 && e.reason == 0 && e.arg == 0,
        ev::ROOM_END => e.aid == ev::NO_AID && e.reason == 0 && e.arg == 0 && e.ds_epoch == 0,
        ev::NO_HISTORY => e.aid == ev::NO_AID && e.reason == 0 && e.arg == 0,
        ev::REJOIN_LIVE => e.aid <= MAX_AID && e.reason == 0 && e.arg == 0,
        ev::REJOIN_REFUSED => {
            (e.aid <= MAX_AID || e.aid == ev::NO_AID) && (rejoin_refused::NOT_STATUE..=rejoin_refused::HOST_GONE).contains(&e.reason) && e.arg == 0
        }
        _ => return Err("kind"),
    };
    if ok {
        Ok(())
    } else {
        Err("event fields")
    }
}

fn encode_table(w: &mut Writer, t: &AssocTable) {
    w.u32(t.bss_epoch);
    w.u8(t.aid_mask);
    w.u8(t.kind);
    w.u16(0);
    for (a, (mac, info)) in t.entries.iter().enumerate() {
        if t.aid_mask & (1 << a) != 0 {
            w.bytes(mac);
            w.bytes(info);
        } else {
            w.zeros(ASSOC_ENTRY_BYTES);
        }
    }
}

fn decode_table(r: &mut Reader, t: u8) -> WireResult<AssocTable> {
    let bss_epoch = r.u32()?;
    let aid_mask = r.u8()?;
    let kind = r.u8()?;
    let res = r.u16()?;
    need(res == 0 && aid_mask & 1 == 1, t, "table head")?;
    let mut entries = [([0u8; 6], [0u8; 30]); 8];
    for (a, e) in entries.iter_mut().enumerate() {
        let mac = r.arr::<6>()?;
        let info = r.arr::<30>()?;
        if aid_mask & (1 << a) == 0 {
            need(mac == [0; 6] && info == [0; 30], t, "entry not zero")?;
        }
        *e = (mac, info);
    }
    Ok(AssocTable { bss_epoch, aid_mask, kind, entries })
}

// ------------------------------------------------------------------ framing

/// A framed spectator R record: `type u8 | len u16 | rseq u32 | body`.
pub fn frame_r(rseq: u32, rtype: u8, body: &[u8]) -> Vec<u8> {
    let mut w = Writer::with(Vec::with_capacity(7 + body.len()));
    w.u8(rtype);
    w.u16(body.len() as u16);
    w.u32(rseq);
    w.bytes(body);
    w.buf
}

/// REJOIN-1: REJOIN_READY body (12 bytes): `ds_epoch u32 | n u32 | reserved u32`. `n` = the first set the returning
/// station will send keys for.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RejoinReady {
    pub ds_epoch: u32,
    pub n: u32,
}

impl RejoinReady {
    pub fn encode_body(&self) -> Vec<u8> {
        let mut w = Writer::new();
        w.u32(self.ds_epoch);
        w.u32(self.n);
        w.u32(0);
        w.buf
    }
    pub fn decode_body(body: &[u8]) -> WireResult<RejoinReady> {
        let t = srt::REJOIN_READY;
        let mut r = Reader::new(body, "rejoin ready");
        let x = RejoinReady { ds_epoch: r.u32()?, n: r.u32()? };
        need(r.u32()? == 0 && r.remaining() == 0, t, "reserved")?;
        Ok(x)
    }
}

/// BOT-1: TAKE_READY body (12 bytes): `ds_epoch u32 | n u32 | com_mask u8 | free_mask u8 | 0 u16`. `n` = the first set
/// the newcomer will send keys for; `com_mask` = the computer players' seats (aids 1..7) its own rebuilt match shows now;
/// GEC-1 (`docs/v35/GEC-1.md`): `free_mask` = the EMPTY seats (player kind 0, aids 1..7, inside the DataSharing aid
/// bitmap; 0 in a team match) it shows, in the byte that was reserved (0) before: the relay gives it the lowest empty seat
/// that is not a member, else the lowest such computer seat (owner, 24 Nov: an empty seat first). free_mask 0 = BOT-1's
/// record byte for byte.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TakeReady {
    pub ds_epoch: u32,
    pub n: u32,
    pub com_mask: u8,
    pub free_mask: u8,
}

impl TakeReady {
    pub fn encode_body(&self) -> Vec<u8> {
        let mut w = Writer::new();
        w.u32(self.ds_epoch);
        w.u32(self.n);
        w.u8(self.com_mask);
        w.u8(self.free_mask);
        w.u16(0);
        w.buf
    }
    pub fn decode_body(body: &[u8]) -> WireResult<TakeReady> {
        let t = srt::TAKE_READY;
        let mut r = Reader::new(body, "take ready");
        let x = TakeReady { ds_epoch: r.u32()?, n: r.u32()?, com_mask: r.u8()?, free_mask: r.u8()? };
        need(r.u16()? == 0 && r.remaining() == 0, t, "reserved")?;
        need(x.com_mask & 1 == 0, t, "com_mask")?;
        // GEC-1: aid 0 is never an empty seat; a seat is either empty or a computer player's
        need(x.free_mask & 1 == 0 && x.free_mask & x.com_mask == 0, t, "free_mask")?;
        Ok(x)
    }
}

/// REJOIN-1: REJOIN_KEYS body: `ds_epoch u32 | first_n u32 | count u8 | 0 u8 | 0 u16 | keys u16 x count` (count
/// 1..=[`REJOIN_KEYS_MAX`]): the keys of sets first_n .. first_n + count - 1.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RejoinKeys {
    pub ds_epoch: u32,
    pub first_n: u32,
    pub keys: Vec<u16>,
}

impl RejoinKeys {
    pub fn encode_body(&self) -> Vec<u8> {
        let mut w = Writer::new();
        w.u32(self.ds_epoch);
        w.u32(self.first_n);
        w.u8(self.keys.len() as u8);
        w.u8(0);
        w.u16(0);
        for k in &self.keys {
            w.u16(*k);
        }
        w.buf
    }
    pub fn decode_body(body: &[u8]) -> WireResult<RejoinKeys> {
        let t = srt::REJOIN_KEYS;
        let mut r = Reader::new(body, "rejoin keys");
        let ds_epoch = r.u32()?;
        let first_n = r.u32()?;
        let count = r.u8()? as usize;
        need(r.u8()? == 0 && r.u16()? == 0, t, "reserved")?;
        need((1..=REJOIN_KEYS_MAX).contains(&count), t, "count")?;
        need(first_n.checked_add(count as u32).is_some(), t, "first_n")?;
        let mut keys = Vec::with_capacity(count);
        for _ in 0..count {
            keys.push(r.u16()?);
        }
        need(r.remaining() == 0, t, "length")?;
        Ok(RejoinKeys { ds_epoch, first_n, keys })
    }
}

/// What a spectator may send (§5.3): SPEC_REQ and NOP (R), BYE and
/// SACK_EXT (C), ECHO and PATH_RESPONSE (U); REJOIN-1: REJOIN_READY (R) and REJOIN_KEYS (U), which the relay reads only
/// from a returning station's session.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Up {
    Req(SpecReq),
    RejoinReady(RejoinReady),
    RejoinKeys(RejoinKeys),
    /// BOT-1: read only from a newcomer's session
    TakeReady(TakeReady),
    /// 3.6 DURUM-ROLE: SPEC_SEED (`crate::seed_wire`), read only from a session with a seed role
    Seed(crate::seed_wire::SeedRec),
    /// 3.7 P-LANCAST: SPEC_OPEN / SPEC_ASSOC / SPEC_SETUP / SPEC_SETS / SPEC_EVENT on the R lane, read only from a cast
    /// source's session (`crate::relay::spect::cast`); anyone else: the protocol error it always was
    Cast(SpectRecord),
    Nop,
    Bye(Bye),
    SackExt,
    Echo(Echo),
    PathResponse([u8; 8]),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UpFrame {
    pub rseq: Option<u32>,
    pub rec: Up,
}

/// Parse a spectator's DATA payload; anything outside the allowed set (or
/// malformed) fails the whole datagram (the relay then ends the spectator
/// with BYE PROTOCOL).
pub fn parse_uplink(payload: &[u8]) -> WireResult<Vec<UpFrame>> {
    let mut out = Vec::new();
    let mut r = Reader::new(payload, "spect frame");
    while r.remaining() > 0 {
        let t = r.u8()?;
        let lane = lane_of(t).ok_or(WireError::UnknownRecord(t))?;
        let len = r.u16()? as usize;
        let rseq = if lane == Lane::R { Some(r.u32()?) } else { None };
        if 3 + if rseq.is_some() { 4 } else { 0 } + len > MAX_RECORD {
            return Err(WireError::BadLength(t));
        }
        let body = r.bytes(len)?;
        let rec = match t {
            srt::SPEC_REQ => match SpectRecord::decode_body(t, body)? {
                SpectRecord::Req(q) => Up::Req(q),
                _ => return Err(WireError::UnknownRecord(t)),
            },
            srt::REJOIN_READY => Up::RejoinReady(RejoinReady::decode_body(body)?),
            srt::REJOIN_KEYS => Up::RejoinKeys(RejoinKeys::decode_body(body)?),
            srt::TAKE_READY => Up::TakeReady(TakeReady::decode_body(body)?),
            crate::seed_wire::SPEC_SEED => Up::Seed(crate::seed_wire::SeedRec::decode_body(body)?),
            srt::SPEC_OPEN | srt::SPEC_SETUP | srt::SPEC_SETS | srt::SPEC_EVENT | srt::SPEC_ASSOC if lane == Lane::R => {
                Up::Cast(SpectRecord::decode_body(t, body)?)
            }
            rt::NOP | rt::BYE | rt::SACK_EXT | rt::ECHO | rt::PATH_RESPONSE => match Record::decode_body(t, body)? {
                Record::Nop => Up::Nop,
                Record::Bye(b) => Up::Bye(b),
                Record::SackExt(_) => Up::SackExt,
                Record::Echo(e) => Up::Echo(e),
                Record::PathResponse(p) => Up::PathResponse(p),
                _ => return Err(WireError::UnknownRecord(t)),
            },
            other => return Err(WireError::UnknownRecord(other)),
        };
        out.push(UpFrame { rseq, rec });
    }
    Ok(out)
}

/// What a spectator receives: the six records, WELCOME (role 2), REJECT,
/// BYE, SACK_EXT, ECHO replies, PATH_CHALLENGE, NOP tombstones.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Down {
    Spect(SpectRecord),
    /// 3.6 DURUM-ROLE: SPEC_SEED (only a session whose WELCOME carried `SERVER_FLAG_SEED` may see one)
    Seed(crate::seed_wire::SeedRec),
    Welcome(Welcome),
    Member(Record),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DownFrame {
    pub rseq: Option<u32>,
    pub rec: Down,
}

/// The spectator side's parser (tests, synthetic spectators): rejects every
/// record a spectator must never receive (BEACON, STATS, MEMBER_EVENT,
/// DS_*, WM_*, PARENT_STATE, SPEC_SEED, SPEC_REQ, ...).
pub fn parse_downlink(payload: &[u8]) -> WireResult<Vec<DownFrame>> {
    let mut out = Vec::new();
    let mut r = Reader::new(payload, "spect frame");
    while r.remaining() > 0 {
        let t = r.u8()?;
        let lane = lane_of(t).ok_or(WireError::UnknownRecord(t))?;
        let len = r.u16()? as usize;
        let rseq = if lane == Lane::R { Some(r.u32()?) } else { None };
        if 3 + if rseq.is_some() { 4 } else { 0 } + len > MAX_RECORD {
            return Err(WireError::BadLength(t));
        }
        let body = r.bytes(len)?;
        let rec = match t {
            srt::SPEC_OPEN | srt::SPEC_SETUP | srt::SPEC_SETS | srt::SPEC_EVENT | srt::SPEC_ASSOC => {
                Down::Spect(SpectRecord::decode_body(t, body)?)
            }
            crate::seed_wire::SPEC_SEED => Down::Seed(crate::seed_wire::SeedRec::decode_body(body)?),
            rt::WELCOME => Down::Welcome(decode_spect_welcome(body)?),
            rt::NOP | rt::REJECT | rt::BYE | rt::SACK_EXT | rt::ECHO | rt::PATH_CHALLENGE => {
                Down::Member(Record::decode_body(t, body)?)
            }
            other => return Err(WireError::UnknownRecord(other)),
        };
        out.push(DownFrame { rseq, rec });
    }
    Ok(out)
}

/// WELCOME of a spectator session: the members' layout with role 2 and the
/// SPECTATE flag (the members' decoder accepts role <= 1 only).
pub fn spect_welcome(spect: u8, mode_: u8, t_drop_ms: u32) -> Welcome {
    Welcome {
        proto: PROTO_VERSION,
        role: ROLE_SPECTATOR,
        slot: spect,
        mode: mode_,
        max_stations: MAX_STATIONS as u8,
        t_drop_ms,
        server_flags: SERVER_FLAG_SPECTATE,
    }
}

pub fn decode_spect_welcome(body: &[u8]) -> WireResult<Welcome> {
    let t = rt::WELCOME;
    let mut r = Reader::new(body, "welcome");
    let proto = r.u16()?;
    let role = r.u8()?;
    let slot = r.u8()?;
    let mode_ = r.u8()?;
    let max_stations = r.u8()?;
    let res = r.u16()?;
    let t_drop_ms = r.u32()?;
    let server_flags = r.u32()?;
    need(res == 0 && r.remaining() == 0, t, "welcome layout")?;
    need(role == ROLE_SPECTATOR && (slot as usize) < SPECT_PER_ROOM, t, "role/slot")?;
    need(mode_ == mode::DEDICATED && max_stations as usize == MAX_STATIONS, t, "mode")?;
    // 3.6 DURUM-ROLE: SEED may stand next to SPECTATE (a seed ticket's session)
    need(server_flags == SERVER_FLAG_SPECTATE || server_flags == SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED, t, "server_flags")?;
    Ok(Welcome { proto, role, slot, mode: mode_, max_stations, t_drop_ms, server_flags })
}

// ------------------------------------------------------------------ HELLO

/// A spectator HELLO (§5.1).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SpectHello {
    pub proto: u16,
    pub ticket_id: [u8; 16],
    /// watch8 (§3)
    pub watch8: [u8; 8],
    pub rom_sha1: [u8; 20],
    pub client_time_ms: u64,
}

/// Decode a HELLO body that carries the SPECTATOR flag: exactly flags 1,
/// mac zero, reserved zero, padding zero. A HELLO with flags 0 is a
/// member's (`Hello::decode`); every other flags value is malformed.
pub fn decode_spect_hello(payload: &[u8]) -> WireResult<SpectHello> {
    if payload.len() != HELLO_LEN - HEADER_LEN - TAG_LEN {
        return Err(WireError::BadHelloLength(payload.len()));
    }
    let mut r = Reader::new(payload, "hello");
    let proto = r.u16()?;
    if r.u16()? != HELLO_FLAG_SPECTATOR {
        return Err(WireError::Reserved(0xFF));
    }
    let ticket_id = r.arr::<16>()?;
    if r.arr::<6>()? != [0u8; 6] || r.u16()? != 0 {
        return Err(WireError::Reserved(0xFF));
    }
    let watch8 = r.arr::<8>()?;
    let rom_sha1 = r.arr::<20>()?;
    let client_time_ms = r.u64()?;
    if r.rest().iter().any(|&b| b != 0) {
        return Err(WireError::HelloPadding);
    }
    Ok(SpectHello { proto, ticket_id, watch8, rom_sha1, client_time_ms })
}

/// The whole spectator HELLO datagram, sealed with `key` (k_c2s).
pub fn hello_datagram(h: &Header, hello: &SpectHello, key: &LaneKey) -> Vec<u8> {
    assert_eq!(h.kind, KIND_HELLO);
    let mut w = Writer::with(Vec::with_capacity(HELLO_LEN));
    h.encode(&mut w);
    w.u16(hello.proto);
    w.u16(HELLO_FLAG_SPECTATOR);
    w.bytes(&hello.ticket_id);
    w.zeros(6);
    w.u16(0);
    w.bytes(&hello.watch8);
    w.bytes(&hello.rom_sha1);
    w.u64(hello.client_time_ms);
    let cur = w.buf.len();
    w.zeros(HELLO_LEN - TAG_LEN - cur);
    let mut buf = w.buf;
    key.seal_datagram(&mut buf);
    buf
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::util::unhex;

    fn hx(s: &str) -> Vec<u8> {
        unhex(&s.split_whitespace().collect::<String>()).unwrap()
    }

    /// BOT-1: the newcomer's TAKE_READY byte for byte as the app writes it (app20/session/spect_link.cpp), its strict
    /// decoder, the two new refusal reasons and the R-lane parse.
    #[test]
    fn take_ready_bytes_and_refusals() {
        let t = TakeReady { ds_epoch: 7, n: 0x1234, com_mask: 0xFC, free_mask: 0 };
        assert_eq!(t.encode_body(), hx("0700000034120000 FC000000"));
        assert_eq!(TakeReady::decode_body(&t.encode_body()).unwrap(), t);
        assert!(TakeReady::decode_body(&hx("0700000034120000 FC010000")).is_err(), "aid 0 is never an empty seat");
        assert!(TakeReady::decode_body(&hx("0700000034120000 FC000100")).is_err(), "reserved");
        // GEC-1: the empty seats in the byte after com_mask, disjoint from it
        let g = TakeReady { ds_epoch: 7, n: 0x1234, com_mask: 0x0C, free_mask: 0xF0 };
        assert_eq!(g.encode_body(), hx("0700000034120000 0CF00000"));
        assert_eq!(TakeReady::decode_body(&g.encode_body()).unwrap(), g);
        assert!(TakeReady::decode_body(&hx("0700000034120000 0C0C0000")).is_err(), "a seat is empty or a computer's");
        assert!(TakeReady::decode_body(&hx("0700000034120000 FD000000")).is_err(), "aid 0 is never a computer seat");
        assert!(TakeReady::decode_body(&hx("0700000034120000 FC00")).is_err(), "short");
        let d = frame_r(4, srt::TAKE_READY, &t.encode_body());
        let up = parse_uplink(&d).unwrap();
        assert_eq!(up, vec![UpFrame { rseq: Some(4), rec: Up::TakeReady(t) }]);
        let ev = |kind, aid, reason| SpectRecord::Event(SpecEvent { ds_epoch: 7, n: 9, kind, aid, reason, arg: 0 }).encode_body();
        for reason in [rejoin_refused::NO_SEAT, rejoin_refused::HOST_GONE] {
            assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_REFUSED, ev::NO_AID, reason)).is_ok());
        }
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_REFUSED, ev::NO_AID, 7)).is_err());
    }

    /// REJOIN-1: the returning station's records, byte for byte as the app writes them
    /// (app20/tests/session_spect/spect_test.cpp), their strict decoders and the two new event kinds.
    #[test]
    fn rejoin_records_bytes_and_refusals() {
        let r = RejoinReady { ds_epoch: 7, n: 0x1234 };
        assert_eq!(r.encode_body(), hx("0700000034120000 00000000"));
        assert_eq!(RejoinReady::decode_body(&r.encode_body()).unwrap(), r);
        assert!(RejoinReady::decode_body(&hx("0700000034120000 01000000")).is_err(), "reserved");
        assert!(RejoinReady::decode_body(&hx("0700000034120000")).is_err(), "short");
        let k = RejoinKeys { ds_epoch: 7, first_n: 0x10, keys: vec![0x0001, 0x2010] };
        assert_eq!(k.encode_body(), hx("0700000010000000 02000000 0100 1020"));
        assert_eq!(RejoinKeys::decode_body(&k.encode_body()).unwrap(), k);
        assert!(RejoinKeys::decode_body(&hx("0700000010000000 00000000")).is_err(), "count 0");
        assert!(RejoinKeys::decode_body(&hx("0700000010000000 02000000 0100")).is_err(), "short");
        assert!(RejoinKeys::decode_body(&hx("0700000010000000 01010000 0100")).is_err(), "reserved");
        let mut too_many = hx("0700000010000000 11000000");
        too_many.extend(std::iter::repeat(0u8).take(34));
        assert!(RejoinKeys::decode_body(&too_many).is_err(), "more than 16");
        // in a spectator's uplink: REJOIN_READY on the R lane, REJOIN_KEYS on the U lane
        let mut d = frame_r(3, srt::REJOIN_READY, &r.encode_body());
        let kb = k.encode_body();
        d.push(srt::REJOIN_KEYS);
        d.extend_from_slice(&(kb.len() as u16).to_le_bytes());
        d.extend_from_slice(&kb);
        let up = parse_uplink(&d).unwrap();
        assert_eq!(up, vec![UpFrame { rseq: Some(3), rec: Up::RejoinReady(r) }, UpFrame { rseq: None, rec: Up::RejoinKeys(k) }]);
        // events: LIVE needs a seat, REFUSED a reason 1..4
        let ev = |kind, aid, reason| SpectRecord::Event(SpecEvent { ds_epoch: 7, n: 9, kind, aid, reason, arg: 0 }).encode_body();
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_LIVE, 2, 0)).is_ok());
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_LIVE, ev::NO_AID, 0)).is_err());
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_REFUSED, 2, rejoin_refused::TAKEN)).is_ok());
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(ev::REJOIN_REFUSED, 2, 0)).is_err());
        assert!(SpectRecord::decode_body(srt::SPEC_EVENT, &ev(11, 2, 0)).is_err(), "still no other kind");
    }

    /// Appendix A.4 of SEY_PROTOCOL.md: (name, type, rseq, body hex).
    fn a4() -> Vec<(&'static str, u8, u32, Vec<u8>)> {
        let setup: Vec<u8> = (0..SETUP_BYTES).map(|i| ((7 * i + 3) % 256) as u8).collect();
        let mut setup_body = hx("07000000150000002801 0000");
        setup_body.extend_from_slice(&setup);
        vec![
            ("req from_start", 0x0A, 1, hx("010100000000000000000000")),
            ("req next_session", 0x0A, 2, hx("020100000000000000000000")),
            ("req resume", 0x0A, 3, hx("01010000070000002a070000")),
            ("open", 0x0B, 4, hx("07000000030000000f05070020000100000158026400000000000000eb170000")),
            ("open resume", 0x0B, 5, hx("07000000030000000f05070020000101010158026400000008070000eb170000")),
            ("setup", 0x0C, 6, setup_body),
            ("assoc", 0x0F, 7, hx("070000000000000002000000030000000702000002b12f5a001000000000000000000000000000000000000000000000000000000000000002b12f5a00110102
       030405060708090a0b0c02000000000000000000000000000000000002b12f5a001215161718191a1b1c1d1e1f20020000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000020000000701000002b12f5a
       001000000000000000000000000000000000000000000000000000000000000002b12f5a00120007000013034200650061000000000000000000000000000000
       0100000002b12f5a0011000700001503430065006d00000000000000000000000000000001000000000000000000000000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
       00000000000000000000000000000000000000000000000000000000")),
            ("sets", 0x0D, 8, hx("0700000000000000060001012900000000000000eb1700001707000720fe11dba80007c0180309ffc0080309c00803092000020002800210200002")),
            ("close", 0x0E, 9, hx("07000000ea17000001ff000000000000")),
            ("join", 0x0E, 10, hx("07000000041000000202000009000000")),
            ("left", 0x0E, 11, hx("07000000041000000303010000000000")),
            ("k1", 0x0E, 12, hx("07000000041000000402000000000000")),
            ("host statue", 0x0E, 13, hx("07000000041000000500000000000000")),
            ("parent lost", 0x0E, 14, hx("07000000041000000600000000000000")),
            ("room end", 0x0E, 15, hx("000000000410000007ff000000000000")),
            ("no history", 0x0E, 16, hx("070000000410000008ff000000000000")),
        ]
    }

    #[test]
    fn golden_records_a4_round_trip() {
        let v = a4();
        assert_eq!(v.len(), 16);
        for (name, t, rseq, body) in v {
            let rec = SpectRecord::decode_body(t, &body).unwrap_or_else(|e| panic!("{}: {:?}", name, e));
            assert_eq!(rec.rtype(), t, "{}", name);
            assert_eq!(rec.encode_body(), body, "{} re-encodes", name);
            let f = frame_r(rseq, t, &body);
            assert_eq!(f[0], t);
            assert_eq!(u16::from_le_bytes([f[1], f[2]]) as usize, body.len());
            assert_eq!(u32::from_le_bytes([f[3], f[4], f[5], f[6]]), rseq);
        }
        // the framed forms printed in A.4 (two short ones checked byte for byte)
        assert_eq!(frame_r(1, 0x0A, &hx("010100000000000000000000")), hx("0a0c0001000000010100000000000000000000"));
        assert_eq!(frame_r(9, 0x0E, &hx("07000000ea17000001ff000000000000")), hx("0e10000900000007000000ea17000001ff000000000000"));
    }

    #[test]
    fn golden_a4_field_values() {
        let v = a4();
        let SpectRecord::Open(o) = SpectRecord::decode_body(0x0B, &v[3].3).unwrap() else { panic!() };
        assert_eq!((o.ds_epoch, o.bss_epoch, o.port, o.l, o.aid_bitmap, o.data_len), (7, 3, 15, 5, 7, 32));
        assert_eq!((o.ds_flags, o.host_engine, o.spec_flags, o.codec, o.first_n, o.live_n), (1, 0, 0, 1, 0, 6123));
        let SpectRecord::Open(o) = SpectRecord::decode_body(0x0B, &v[4].3).unwrap() else { panic!() };
        assert_eq!((o.host_engine, o.spec_flags, o.first_n), (host_engine::INTERP, open_flags::RESUME, 1800));
        let SpectRecord::Assoc(a) = SpectRecord::decode_body(0x0F, &v[6].3).unwrap() else { panic!() };
        assert_eq!(a.tables.len(), 2);
        assert_eq!((a.tables[0].bss_epoch, a.tables[0].kind, a.tables[0].aid_mask), (3, table_kind::MATCH, 7));
        assert_eq!((a.tables[1].bss_epoch, a.tables[1].kind, a.tables[1].aid_mask), (2, table_kind::LOBBY, 7));
        let SpectRecord::Sets(s) = SpectRecord::decode_body(0x0D, &v[7].3).unwrap() else { panic!() };
        assert_eq!((s.first_n, s.count, s.flags, s.t_us, s.live_n, s.data.len()), (0, 6, 1, 41, 6123, 35));
    }

    #[test]
    fn strict_decoder_refuses_reserved_and_out_of_range() {
        let v = a4();
        // a set reserved field in SPEC_REQ, SPEC_OPEN and SPEC_EVENT (the reference model's three refusals)
        let mut q = v[0].3.clone();
        q[2] = 1;
        assert!(SpectRecord::decode_body(0x0A, &q).is_err());
        let mut o = v[3].3.clone();
        o[22] = 1;
        assert!(SpectRecord::decode_body(0x0B, &o).is_err());
        let mut e = v[9].3.clone();
        e[11] = 1;
        assert!(SpectRecord::decode_body(0x0E, &e).is_err());
        // the seed path stays reserved: SEED_OK, SEED_AVAIL, SPEC_SEED
        let mut q = v[0].3.clone();
        q[0] |= req_flags::SEED_OK_RESERVED;
        assert!(SpectRecord::decode_body(0x0A, &q).is_err());
        let mut o = v[3].3.clone();
        o[16] |= open_flags::SEED_AVAIL_RESERVED;
        assert!(SpectRecord::decode_body(0x0B, &o).is_err());
        assert!(SpectRecord::decode_body(srt::SPEC_SEED_RESERVED, &[]).is_err());
        assert!(parse_downlink(&frame_r(1, srt::SPEC_SEED_RESERVED, &[0; 4])).is_err());
        // both mode bits, no mode bit, a codec bit beyond SPLR
        for f in [0u8, 3] {
            let mut q = v[0].3.clone();
            q[0] = f;
            assert!(SpectRecord::decode_body(0x0A, &q).is_err());
        }
        let mut q = v[0].3.clone();
        q[1] = 3;
        assert!(SpectRecord::decode_body(0x0A, &q).is_err());
        // body consumed exactly
        let mut e = v[9].3.clone();
        e.push(0);
        assert!(SpectRecord::decode_body(0x0E, &e).is_err());
        assert!(SpectRecord::decode_body(0x0E, &v[9].3[..15]).is_err());
        // SPEC_SETS: across a chunk end, CHUNK_END without the last set, an empty data
        let mut s = v[7].3.clone();
        s[4..8].copy_from_slice(&598u32.to_le_bytes());
        s[10] = 0;
        assert!(SpectRecord::decode_body(0x0D, &s).is_err());
        let mut s = v[7].3.clone();
        s[10] = 3;
        assert!(SpectRecord::decode_body(0x0D, &s).is_err());
        assert!(SpectRecord::decode_body(0x0D, &v[7].3[..24]).is_err());
        // SPEC_ASSOC: a non-zero entry whose bit is clear
        let mut a = v[6].3.clone();
        a[12 + 4] = 0x03;
        assert!(SpectRecord::decode_body(0x0F, &a).is_err());
    }

    #[test]
    fn uplink_allows_only_the_spectator_set() {
        let req = frame_r(1, srt::SPEC_REQ, &hx("010100000000000000000000"));
        let f = parse_uplink(&req).unwrap();
        assert!(matches!(f[0].rec, Up::Req(_)));
        assert_eq!(f[0].rseq, Some(1));
        let echo = encode_framed(None, &Record::Echo(Echo { nonce: 5, reply: false }));
        assert!(matches!(parse_uplink(&echo).unwrap()[0].rec, Up::Echo(_)));
        for rec in [
            Record::DsAck(DsAck { ds_epoch: 1, next: 0, sack: 0 }),
            Record::PathChallenge([1; 8]),
            Record::Beacon(Beacon { bss_epoch: 1, version: 1, flags: 0, pparam: vec![], ginfo: vec![] }),
        ] {
            assert!(parse_uplink(&encode_framed(None, &rec)).is_err(), "{:?}", rec);
        }
        assert!(parse_uplink(&encode_framed(Some(1), &Record::DsOpen(DsOpen {
            ds_epoch: 1, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 1, data_len: 32, l: 2, flags: 0, k: 0, j: 0
        }))).is_err());
        // a relay-to-spectator record sent upstream: 3.7 P-LANCAST reads it as a cast record (a cast source sends the
        // match this way); the relay drops any other session that sends one with BYE PROTOCOL (`relay_spect.rs`,
        // tests/lan_cast.rs caps_roles_and_the_switch). A body that does not decode is still refused here.
        let ev = parse_uplink(&frame_r(1, srt::SPEC_EVENT, &hx("07000000ea17000001ff000000000000"))).unwrap();
        assert!(matches!(ev[0].rec, Up::Cast(SpectRecord::Event(_))));
        assert!(parse_uplink(&frame_r(1, srt::SPEC_EVENT, &hx("0700"))).is_err());
    }

    #[test]
    fn welcome_role_2_is_refused_by_the_members_decoder() {
        let w = spect_welcome(3, mode::DEDICATED, 5000);
        let mut wr = Writer::new();
        Record::Welcome(w.clone()).encode_body(&mut wr);
        assert!(Record::decode_body(rt::WELCOME, &wr.buf).is_err(), "frozen clients never accept role 2");
        assert_eq!(decode_spect_welcome(&wr.buf).unwrap(), w);
        let mut b = wr.buf.clone();
        b[13] = 1; // server_flags bit 0 PARTY on a spectator
        assert!(decode_spect_welcome(&b).is_err());
    }

    /// Appendix A.5: the spectator HELLO with the golden ticket, now as B2W/3 (SEC-3): the clear part is A.5's
    /// first 56 bytes with version 3, the rest opens to A.5's plaintext.
    #[test]
    fn golden_spectator_hello_a5() {
        use crate::proto::crypto::Ticket;
        let t = Ticket { id: core::array::from_fn(|i| i as u8), secret: core::array::from_fn(|i| 0xA0 + i as u8) };
        let keys = t.session_keys(0x1122334455667788);
        let h = Header { kind: KIND_HELLO, echo: false, session_id: 0x1122334455667788, seq: 1, r_ack: 0, r_sack: 0, t_tx: 0x01020304, t_echo: 0, t_held: 0 };
        let mut watch8 = [0u8; 8];
        watch8.copy_from_slice(&hx("b12ecbfed8451c64"));
        let sh = SpectHello { proto: 2, ticket_id: t.id, watch8, rom_sha1: [0x5A; 20], client_time_ms: 0x199C82CC000 };
        let d = hello_datagram(&h, &sh, &keys.c2s);
        let mut want = hx("b2570201887766554433221101000000000000000000000004030201000000000000000002000100000102030405060708090a0b0c0d0e0f0000000000000000
            b12ecbfed8451c645a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a00c02cc89901000000000000000000000000000000000000000000000000000000000000
            00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000
            00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000003f0607a453620fdc");
        want[2] = VERSION;
        want.truncate(HELLO_LEN - 8); // A.5's plaintext without its 8-byte HMAC tag
        assert_eq!(d.len(), HELLO_LEN);
        assert_eq!(&d[..HEADER_LEN + HELLO_CLEAR], &want[..HEADER_LEN + HELLO_CLEAR]);
        assert_ne!(&d[HEADER_LEN + HELLO_CLEAR..HELLO_LEN - TAG_LEN], &want[HEADER_LEN + HELLO_CLEAR..HELLO_LEN - TAG_LEN]);
        let plain = keys.c2s.open_datagram(&d).unwrap();
        assert_eq!(&plain[..HELLO_LEN - TAG_LEN], &want[..HELLO_LEN - TAG_LEN]);
        let hd = Header::decode(&d).unwrap();
        assert_eq!(hd.kind, KIND_HELLO);
        assert_eq!(decode_spect_hello(payload_of(&plain)).unwrap(), sh);
        // the members' decoder refuses it (non-zero flags), so a member path never binds a spectator
        assert!(Hello::decode(payload_of(&plain)).is_err());
    }
}
