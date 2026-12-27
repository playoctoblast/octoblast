//! 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`; design `docs/v36/E-DURUM-TASARIM.md` §6 row 2): the bytes of SPEC_SEED
//! (0x10), the spectator lane's record that carries the round-start state container ("B2DZ" v1, `app20/session/durum_box.*`)
//! from the match parent to the relay and from the relay to a newcomer.
//!
//! One R-lane record type, five sub-records (the body's first byte), little-endian like every record of the lane:
//!
//! | sub | name   | bytes | layout |
//! |-----|--------|-------|--------|
//! | 1   | OPEN   | 72    | `sub u8, box_kind u8 (1 full, 2 delta), point u8 (1 J, 2 R, 3 P), flags u8 = 0, xfer u32, ds_epoch u32, n u32, size u32, sha256 [32], base_epoch u32, base_n u32, watch8 [8], reserved u32 = 0` |
//! | 2   | DATA   | 13..  | `sub u8, 0 u8, 0 u16, xfer u32, offset u32, data [1..=SEED_DATA_MAX]` |
//! | 3   | END    | 16    | `sub u8, 0 u8, 0 u16, xfer u32, size u32, 0 u32` |
//! | 4   | STATUS | 16    | `sub u8, code u8, 0 u16, xfer u32, ds_epoch u32, n u32` |
//! | 5   | READY  | 16    | `sub u8, 0 u8, 0 u16, ds_epoch u32, n u32, 0 u32` |
//!
//! `(ds_epoch, n)` is the container's key (the core's `Key`: the DataSharing session and the last consumed set); a delta
//! names its base's key in `base_epoch / base_n` (a full container: both 0). `sha256` is the SHA-256 of the whole
//! container. `xfer` numbers one container's transfer on one session (the sender picks it; a new OPEN replaces an open
//! transfer).
//!
//! Who sends what (the relay enforces it; anything else is the protocol error a spectator lane record always was):
//! - the match parent's uploader session (lobby `SeedHost`): OPEN, DATA, END;
//! - the relay to the uploader: STATUS; to a newcomer: OPEN, DATA, END, STATUS;
//! - a newcomer: READY (its console loaded the container of that key and caught up).
//!
//! G-SUNUCU-NOKTA (ruling 291): point P is the host's *replay point*, a round start as a delta against the previous round
//! start (the container's own header says R, kind delta). Only the uploader sends it, and only to a relay whose lobby
//! answered its SeedHost with `points` (`--replays on --replay-points on`); the relay never stores it as a newcomer's base
//! and never sends it on (it goes to the server replay's round points, `relay_b5`). A relay or a lansrv that does not
//! announce points never sees one.
//!
//! The decoders are strict (reserved bytes zero, exact lengths); the caps ([`SEED_FULL_MAX`], [`SEED_DELTA_MAX`]) are
//! checked by the receiver against OPEN.size before it buffers a byte (an over-cap OPEN gets STATUS TOO_LARGE, it is not
//! a protocol error, so the room goes on).

use crate::proto::wire::*;

/// The record type (it was `srt::SPEC_SEED_RESERVED` before 3.6).
pub const SPEC_SEED: u8 = 0x10;

pub mod sub {
    pub const OPEN: u8 = 1;
    pub const DATA: u8 = 2;
    pub const END: u8 = 3;
    pub const STATUS: u8 = 4;
    pub const READY: u8 = 5;
}

pub mod box_kind {
    pub const FULL: u8 = 1;
    pub const DELTA: u8 = 2;
}

pub mod point {
    /// Results entry
    pub const J: u8 = 1;
    /// round start
    pub const R: u8 = 2;
    /// G-SUNUCU-NOKTA: a replay point (a round start as a delta against the previous one; uploader to relay only)
    pub const P: u8 = 3;
}

/// STATUS codes.
pub mod status {
    /// (to the uploader) the container is stored
    pub const STORED: u8 = 0;
    /// OPEN.size above the cap of its kind, or DATA past OPEN.size
    pub const TOO_LARGE: u8 = 1;
    /// END: the received bytes' SHA-256 (or length) is not OPEN's
    pub const BAD_SHA: u8 = 2;
    /// OPEN.watch8 is not the room's
    pub const IDENTITY: u8 = 3;
    /// no running DataSharing session of that epoch in the room
    pub const NO_SESSION: u8 = 4;
    /// a delta whose base the relay does not hold (its key, or its state SHA-256 at container offset 64)
    pub const NO_BASE: u8 = 5;
    /// the room's or the relay's seed memory is full
    pub const FULL: u8 = 6;
    /// DATA out of order (offset is not the next byte) or for no open transfer
    pub const BAD_DATA: u8 = 7;
    /// the transfer stalled (no DATA for [`SEED_UPLOAD_IDLE_US`])
    pub const TIMEOUT: u8 = 8;
    /// the container's own header is not B2DZ v1 of OPEN's kind, point, key and length, or of another game
    pub const HEADER: u8 = 9;
    /// (to a newcomer) it was not READY within [`SYNC_CAP_US`] of its J, or the round started first: it tries the next J
    pub const MISSED: u8 = 10;
    /// the match parent is gone (host statue, lost, migration): every transfer and wait of the room ends
    pub const HOST_GONE: u8 = 11;
    /// the match ended: every transfer and wait of the room ends
    pub const MATCH_END: u8 = 12;
    /// (to a newcomer) the host said no
    pub const REFUSED: u8 = 13;
    /// (to a newcomer) the host said yes (or it returns to its own seat): containers follow at the next J
    pub const GRANTED: u8 = 14;
    /// (to a newcomer) [`SEED_MISSES_MAX`] Js missed: no more tries in this match
    pub const FAILED: u8 = 15;
    /// (to a newcomer) its READY was taken
    pub const READY_OK: u8 = 16;
    /// (to a newcomer) a READY for another key than the one it was sent
    pub const READY_BAD: u8 = 17;
    pub const MAX: u8 = 17;
}

/// The seed role of a spectator ticket (`RelayCmd::SeedRole.role`).
pub mod seed_role {
    pub const NONE: u8 = 0;
    /// the match parent's uploader (lobby `SeedHost`)
    pub const HOST: u8 = 1;
    /// a newcomer that asked the host (lobby `SpectateRoom` take + seed)
    pub const ASKED: u8 = 2;
    /// a player returning to its own seat (lobby `RejoinRoom` + seed): granted without a question
    pub const OWN: u8 = 3;
    /// DURUM-YOLLAR: a spectator that watches from the next round (lobby `SpectateRoom` mode "now" + seed): granted without a
    /// question, on a plain spectator ticket; it takes no seat, so the host never waits for it (not in SeedPoll)
    pub const WATCH: u8 = 4;
}

/// The core's caps (`app20/session/durum_box.h` kCapFullBytes / kCapDeltaBytes).
pub const SEED_FULL_MAX: usize = 4 << 20;
pub const SEED_DELTA_MAX: usize = 1 << 20;
/// The container's fixed header (`kFixedHeader`): the relay reads it once these bytes arrived.
pub const SEED_BOX_HEAD: usize = 112;
/// The container's state SHA-256 and a delta's base state SHA-256 (byte ranges of the fixed header).
pub const BOX_STATE_SHA: std::ops::Range<usize> = 24..56;
pub const BOX_BASE_SHA: std::ops::Range<usize> = 64..96;
/// DATA head; data per record at most (MAX_RECORD - framing 7 - head 12).
pub const SEED_DATA_HEAD: usize = 12;
pub const SEED_DATA_MAX: usize = MAX_RECORD - 7 - SEED_DATA_HEAD;
pub const SEED_OPEN_BYTES: usize = 72;
/// Seed memory of one room (stored base + delta + the transfer in flight) and of the relay (every room).
pub const SEED_ROOM_MAX: usize = 6 << 20;
pub const SEED_RELAY_MAX: usize = 64 << 20;
/// An upload with no DATA for this long is dropped (STATUS TIMEOUT).
pub const SEED_UPLOAD_IDLE_US: u64 = 10_000_000;
/// Ruling 287 item 4: a newcomer that is not READY within one minute of its J tries the next round.
pub const SYNC_CAP_US: u64 = 60_000_000;
/// 3.7 N-CILA (N-HOSTDONUS KI-2): a room whose uploader has no live session this long ends the newcomers that still wait for a
/// state (HOST_GONE: they play from set 0). An app that lost its registration registers again within about 5 s
pub const SEED_UP_GONE_US: u64 = 15_000_000;
/// The same cap in DataSharing sets (59.8261 sets/s): what a newcomer's ring must hold (job 5: `kRingMax`).
pub const SYNC_CAP_SETS: u32 = 3590;
/// Js a newcomer may miss before it gets FAILED.
pub const SEED_MISSES_MAX: u32 = 3;
/// Down-link pacing of the seed records per newcomer (dedicated relay) and for the relay as a whole.
pub const SEED_BYTES_PER_S: u64 = 192 << 10;
pub const SEED_BYTES_PER_S_LAN: u64 = 1 << 20;
pub const SEED_BYTES_PER_S_RELAY: u64 = 2 << 20;
/// Seed records enter a session's link only while its unacked R bytes are below this.
pub const SEED_INFLIGHT_MAX: usize = 128 << 10;
/// 3.6 SEED-KUYRUK (H-304): the items a session's seed queue may hold (STATUS records waiting for the link's R window,
/// containers). A container is one item whatever its size (its bytes are the room store's, shared), and its in-flight
/// window ([`SEED_INFLIGHT_MAX`]) lives in the link, not here; an honest session queues at most three containers (the
/// one in progress, a newer base, its J) and a handful of STATUS records per round. A session that would queue more
/// (a peer that floods records and never acks the answers) is dropped with BYE QUEUE_CAP, as the spectator lane's cap.
pub const SEED_QUEUE_MAX: usize = 256;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SeedOpen {
    pub box_kind: u8,
    pub point: u8,
    pub xfer: u32,
    pub ds_epoch: u32,
    pub n: u32,
    pub size: u32,
    pub sha256: [u8; 32],
    pub base_epoch: u32,
    pub base_n: u32,
    pub watch8: [u8; 8],
}

impl SeedOpen {
    /// The cap of this OPEN's kind.
    pub fn cap(&self) -> usize {
        if self.box_kind == box_kind::FULL {
            SEED_FULL_MAX
        } else {
            SEED_DELTA_MAX
        }
    }
    pub fn key(&self) -> (u32, u32) {
        (self.ds_epoch, self.n)
    }
    pub fn base_key(&self) -> (u32, u32) {
        (self.base_epoch, self.base_n)
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SeedRec {
    Open(SeedOpen),
    Data { xfer: u32, offset: u32, data: Vec<u8> },
    End { xfer: u32, size: u32 },
    Status { code: u8, xfer: u32, ds_epoch: u32, n: u32 },
    Ready { ds_epoch: u32, n: u32 },
}

fn need(c: bool, what: &'static str) -> WireResult<()> {
    if c {
        Ok(())
    } else {
        Err(WireError::BadField(SPEC_SEED, what))
    }
}

impl SeedRec {
    pub fn encode_body(&self) -> Vec<u8> {
        let mut w = Writer::new();
        match self {
            SeedRec::Open(o) => {
                w.u8(sub::OPEN);
                w.u8(o.box_kind);
                w.u8(o.point);
                w.u8(0);
                w.u32(o.xfer);
                w.u32(o.ds_epoch);
                w.u32(o.n);
                w.u32(o.size);
                w.bytes(&o.sha256);
                w.u32(o.base_epoch);
                w.u32(o.base_n);
                w.bytes(&o.watch8);
                w.u32(0);
            }
            SeedRec::Data { xfer, offset, data } => {
                w.u8(sub::DATA);
                w.u8(0);
                w.u16(0);
                w.u32(*xfer);
                w.u32(*offset);
                w.bytes(data);
            }
            SeedRec::End { xfer, size } => {
                w.u8(sub::END);
                w.u8(0);
                w.u16(0);
                w.u32(*xfer);
                w.u32(*size);
                w.u32(0);
            }
            SeedRec::Status { code, xfer, ds_epoch, n } => {
                w.u8(sub::STATUS);
                w.u8(*code);
                w.u16(0);
                w.u32(*xfer);
                w.u32(*ds_epoch);
                w.u32(*n);
            }
            SeedRec::Ready { ds_epoch, n } => {
                w.u8(sub::READY);
                w.u8(0);
                w.u16(0);
                w.u32(*ds_epoch);
                w.u32(*n);
                w.u32(0);
            }
        }
        w.buf
    }

    /// Strict decode of a SPEC_SEED body.
    pub fn decode_body(body: &[u8]) -> WireResult<SeedRec> {
        let mut r = Reader::new(body, "spec seed");
        let s = r.u8()?;
        let rec = match s {
            sub::OPEN => {
                let box_kind = r.u8()?;
                let pt = r.u8()?;
                need(r.u8()? == 0, "open flags")?;
                let o = SeedOpen {
                    box_kind,
                    point: pt,
                    xfer: r.u32()?,
                    ds_epoch: r.u32()?,
                    n: r.u32()?,
                    size: r.u32()?,
                    sha256: r.arr::<32>()?,
                    base_epoch: r.u32()?,
                    base_n: r.u32()?,
                    watch8: r.arr::<8>()?,
                };
                need(r.u32()? == 0, "open reserved")?;
                need(box_kind == box_kind::FULL || box_kind == box_kind::DELTA, "box_kind")?;
                need(pt == point::J || pt == point::R || pt == point::P, "point")?;
                // a round start is always the base (full); a replay point always a delta; a full container names no base
                need(!(pt == point::R && box_kind != box_kind::FULL), "R not full")?;
                need(!(pt == point::P && box_kind != box_kind::DELTA), "P not a delta")?;
                need(box_kind == box_kind::DELTA || (o.base_epoch == 0 && o.base_n == 0), "full with a base")?;
                need(o.size as usize >= SEED_BOX_HEAD, "size")?;
                SeedRec::Open(o)
            }
            sub::DATA => {
                need(r.u8()? == 0 && r.u16()? == 0, "data reserved")?;
                let xfer = r.u32()?;
                let offset = r.u32()?;
                let data = r.rest().to_vec();
                need(!data.is_empty() && data.len() <= SEED_DATA_MAX, "data length")?;
                need(offset.checked_add(data.len() as u32).is_some(), "data offset")?;
                return Ok(SeedRec::Data { xfer, offset, data });
            }
            sub::END => {
                need(r.u8()? == 0 && r.u16()? == 0, "end reserved")?;
                let xfer = r.u32()?;
                let size = r.u32()?;
                need(r.u32()? == 0, "end reserved")?;
                SeedRec::End { xfer, size }
            }
            sub::STATUS => {
                let code = r.u8()?;
                need(r.u16()? == 0, "status reserved")?;
                need(code <= status::MAX, "status code")?;
                SeedRec::Status { code, xfer: r.u32()?, ds_epoch: r.u32()?, n: r.u32()? }
            }
            sub::READY => {
                need(r.u8()? == 0 && r.u16()? == 0, "ready reserved")?;
                let ds_epoch = r.u32()?;
                let n = r.u32()?;
                need(r.u32()? == 0, "ready reserved")?;
                SeedRec::Ready { ds_epoch, n }
            }
            _ => return Err(WireError::BadField(SPEC_SEED, "sub")),
        };
        need(r.remaining() == 0, "length")?;
        Ok(rec)
    }

    /// An uplink record of the match parent's uploader.
    pub fn from_uploader(&self) -> bool {
        matches!(self, SeedRec::Open(_) | SeedRec::Data { .. } | SeedRec::End { .. })
    }
    /// An uplink record of a newcomer.
    pub fn from_newcomer(&self) -> bool {
        matches!(self, SeedRec::Ready { .. })
    }
}

/// What the relay reads in a container's fixed header (B2DZ v1, `durum_box.h`; offsets as `tools/durum/b2dz.py`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct BoxHead {
    pub version: u16,
    pub kind: u8,
    pub point: u8,
    pub epoch: u32,
    pub n: u32,
    pub base_epoch: u32,
    pub base_n: u32,
    pub total: u32,
    /// the identity strings' lengths (static id, room class, game SHA-1 hex)
    pub ls: u8,
    pub lc: u8,
    pub lg: u8,
}

/// The container's fixed header, if `b` holds at least [`SEED_BOX_HEAD`] bytes of a B2DZ v1 container.
pub fn box_head(b: &[u8]) -> Option<BoxHead> {
    if b.len() < SEED_BOX_HEAD || &b[..4] != b"B2DZ" {
        return None;
    }
    let u16_at = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]);
    let u32_at = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    Some(BoxHead {
        version: u16_at(4),
        kind: b[8],
        point: b[9],
        epoch: u32_at(12),
        n: u32_at(16),
        base_epoch: u32_at(56),
        base_n: u32_at(60),
        total: u32_at(108),
        ls: b[104],
        lc: b[105],
        lg: b[106],
    })
}

/// The game SHA-1 (hex, 40) the container names, once its identity strings arrived.
pub fn box_game_sha1(b: &[u8], h: &BoxHead) -> Option<String> {
    let at = SEED_BOX_HEAD + h.ls as usize + h.lc as usize;
    let end = at + h.lg as usize;
    if b.len() < end {
        return None;
    }
    String::from_utf8(b[at..end].to_vec()).ok()
}

/// The checks of a container's header against its OPEN and the room's ROM: None = good, else the STATUS code. A replay
/// point (OPEN point P) is a round-start container (header point R).
pub fn box_check(h: &BoxHead, o: &SeedOpen) -> Option<u8> {
    let header_point = if o.point == point::P { point::R } else { o.point };
    let ok = h.version == 1
        && h.kind == o.box_kind
        && h.point == header_point
        && (h.epoch, h.n) == o.key()
        && (h.kind != box_kind::DELTA || (h.base_epoch, h.base_n) == o.base_key())
        && h.total == o.size;
    (!ok).then_some(status::HEADER)
}

pub fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{:02x}", x)).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn open() -> SeedOpen {
        SeedOpen {
            box_kind: box_kind::DELTA,
            point: point::J,
            xfer: 7,
            ds_epoch: 3,
            n: 4321,
            size: 70_000,
            sha256: [0xAB; 32],
            base_epoch: 3,
            base_n: 1200,
            watch8: [1, 2, 3, 4, 5, 6, 7, 8],
        }
    }

    #[test]
    fn every_sub_round_trips_with_its_length() {
        let recs = vec![
            (SeedRec::Open(open()), SEED_OPEN_BYTES),
            (SeedRec::Data { xfer: 7, offset: 1064, data: vec![9; SEED_DATA_MAX] }, SEED_DATA_HEAD + SEED_DATA_MAX),
            (SeedRec::End { xfer: 7, size: 70_000 }, 16),
            (SeedRec::Status { code: status::STORED, xfer: 7, ds_epoch: 3, n: 4321 }, 16),
            (SeedRec::Ready { ds_epoch: 3, n: 4321 }, 16),
        ];
        for (r, len) in recs {
            let b = r.encode_body();
            assert_eq!(b.len(), len, "{:?}", r);
            assert_eq!(SeedRec::decode_body(&b).unwrap(), r);
        }
        assert!(SEED_DATA_MAX + 7 + SEED_DATA_HEAD <= MAX_RECORD);
    }

    #[test]
    fn strict_decoding_refuses_every_odd_byte() {
        let good = SeedRec::Open(open()).encode_body();
        for (i, what) in [(3usize, "flags"), (68, "reserved")] {
            let mut b = good.clone();
            b[i] = 1;
            assert!(SeedRec::decode_body(&b).is_err(), "{}", what);
        }
        let mut b = good.clone();
        b[1] = 3; // box kind
        assert!(SeedRec::decode_body(&b).is_err());
        let mut b = good.clone();
        b[2] = 0; // point
        assert!(SeedRec::decode_body(&b).is_err());
        let mut b = good.clone();
        b[2] = point::R; // an R must be full
        assert!(SeedRec::decode_body(&b).is_err());
        let mut b = good.clone();
        b[2] = point::P; // G-SUNUCU-NOKTA: a replay point is a delta
        assert!(SeedRec::decode_body(&b).is_ok());
        b[1] = box_kind::FULL;
        b[52..60].fill(0);
        assert!(SeedRec::decode_body(&b).is_err(), "a full replay point");
        let mut b = good.clone();
        b[2] = 4;
        assert!(SeedRec::decode_body(&b).is_err());
        let mut o = open();
        o.box_kind = box_kind::FULL; // a full one names no base
        assert!(SeedRec::decode_body(&SeedRec::Open(o.clone()).encode_body()).is_err());
        o.base_epoch = 0;
        o.base_n = 0;
        assert!(SeedRec::decode_body(&SeedRec::Open(o.clone()).encode_body()).is_ok());
        o.size = 111;
        assert!(SeedRec::decode_body(&SeedRec::Open(o).encode_body()).is_err());
        // lengths
        assert!(SeedRec::decode_body(&good[..71]).is_err());
        let mut b = good.clone();
        b.push(0);
        assert!(SeedRec::decode_body(&b).is_err());
        assert!(SeedRec::decode_body(&[]).is_err());
        assert!(SeedRec::decode_body(&[6, 0, 0, 0]).is_err());
        // DATA: empty, too long, offset overflow
        assert!(SeedRec::decode_body(&SeedRec::Data { xfer: 1, offset: 0, data: vec![] }.encode_body()).is_err());
        assert!(SeedRec::decode_body(&SeedRec::Data { xfer: 1, offset: 0, data: vec![0; SEED_DATA_MAX + 1] }.encode_body()).is_err());
        assert!(SeedRec::decode_body(&SeedRec::Data { xfer: 1, offset: u32::MAX, data: vec![0; 2] }.encode_body()).is_err());
        // STATUS: unknown code
        let mut b = SeedRec::Status { code: 0, xfer: 0, ds_epoch: 0, n: 0 }.encode_body();
        b[1] = status::MAX + 1;
        assert!(SeedRec::decode_body(&b).is_err());
        // READY / END reserved
        let mut b = SeedRec::Ready { ds_epoch: 1, n: 2 }.encode_body();
        b[15] = 1;
        assert!(SeedRec::decode_body(&b).is_err());
        let mut b = SeedRec::End { xfer: 1, size: 200 }.encode_body();
        b[1] = 1;
        assert!(SeedRec::decode_body(&b).is_err());
    }

    #[test]
    fn the_container_header_is_read_and_checked() {
        let mut b = vec![0u8; 200];
        b[..4].copy_from_slice(b"B2DZ");
        b[4..6].copy_from_slice(&1u16.to_le_bytes());
        b[8] = box_kind::DELTA;
        b[9] = point::J;
        b[12..16].copy_from_slice(&3u32.to_le_bytes());
        b[16..20].copy_from_slice(&4321u32.to_le_bytes());
        b[56..60].copy_from_slice(&3u32.to_le_bytes());
        b[60..64].copy_from_slice(&1200u32.to_le_bytes());
        b[104] = 2;
        b[105] = 2;
        b[106] = 4;
        b[108..112].copy_from_slice(&70_000u32.to_le_bytes());
        b[116..120].copy_from_slice(b"a681");
        let h = box_head(&b).unwrap();
        assert_eq!(box_game_sha1(&b, &h).as_deref(), Some("a681"));
        assert_eq!(box_check(&h, &open()), None);
        let mut o = open();
        o.n += 1;
        assert_eq!(box_check(&h, &o), Some(status::HEADER));
        let mut o = open();
        o.size += 1;
        assert_eq!(box_check(&h, &o), Some(status::HEADER));
        // G-SUNUCU-NOKTA: a replay point's OPEN (point P) names a round-start container (header point R)
        let mut o = open();
        o.point = point::P;
        assert_eq!(box_check(&h, &o), Some(status::HEADER), "a J container is no replay point");
        b[9] = point::R;
        assert_eq!(box_check(&box_head(&b).unwrap(), &o), None);
        assert_eq!(box_check(&box_head(&b).unwrap(), &open()), Some(status::HEADER), "an R container under a J OPEN");
        b[0] = b'X';
        assert!(box_head(&b).is_none());
        assert!(box_head(&b[..111]).is_none());
    }
}
