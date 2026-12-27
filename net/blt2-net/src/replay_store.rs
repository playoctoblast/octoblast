//! B5-1 (3.5): the dedicated server stores the internet matches it relays (rulings 125, 143, 150; the B5 addendum to
//! the SEY protocol is `docs/v35/B5_PROTOCOL.md`, the job report `docs/v35/B5-1.md`).
//!
//! - **What is stored:** only the room's spectator lane of one DataSharing session, as the relay's spectator store holds
//!   it (SEY_PROTOCOL §6): SPEC_OPEN, the SPLR batches (SPEC_SETS: the players' keys), the match events, the setup block
//!   and the association tables. No emulator state, no savestate, nothing ROM-derived. The personal data that SEY §13
//!   keeps "in transit only" never reaches the disk: the friend tokens of the setup block are zeroed, every MAC of the
//!   association tables is replaced by a virtual MAC and their request data / SSIDs are zeroed ([`sanitize_setup`],
//!   [`sanitize_assoc`]; done on the relay thread, before anything leaves the relay's store). Player names stay, as the
//!   live match shows them (ruling 143).
//! - **Who records:** the relay, at the end of each session of a watchable room (`relay::spect` captures, the
//!   [`ReplaySink`] carries them to the writer thread); nobody uploads.
//! - **Off the hot path:** the relay thread only copies the closed session (at most the 16 MiB room cap) into a
//!   [`Capture`] and offers it with `try_send`; a full queue drops the recording (counted), it never waits. Decoding,
//!   hashing, the file, `fsync` and the sweep run on the `blt2-replays` thread ([`spawn_writer`]).
//! - **Crash safety:** a file is written to `<dir>/tmp/`, synced, renamed into place and the folder synced; a crash
//!   leaves either the old state or the new file, never a torn file. Leftover `tmp/*.part` files are removed at start.
//! - **Retention (ruling 143):** 90 days or 2 GiB, whichever fills first; the oldest goes first. Also a file-count cap
//!   and a per-file cap. Deleting by hand is the owner's kit tool (`tools/pkg/server-replays/`); there is no network
//!   delete request. The writer rescans the folder every minute, so a file the tool removed leaves the list.
//! - **Same match once:** the file name is the match id ([`match_id`]); a second recording of the same id is kept only
//!   when it is a longer recording with the same sets on the overlap ("extended"), otherwise it is dropped.
//! - **Requests** (`crate::lobby_replay`): the list and the download in parts; every request field is treated as
//!   hostile, a path is only ever built from an id this server wrote (an index key), never from client text.
//! - **Round points** (3.6 DURUM-TEKRAR, G-SUNUCU-NOKTA, ruling 291; `--replay-points on`): the relay hands every point
//!   of a recorded session to the writer as it comes ([`PointMsg`]); the writer appends it to the room's stream file in
//!   `tmp/` ([`crate::replay_points::Stream`]: nothing of a match's points stays in memory). The session's capture
//!   finishes the stream into `<id>.b5p` beside the `.b5r` (after it; both count in `max_bytes`; eviction and the
//!   rescan keep or drop them together). A crash leaves the stream in `tmp/`, removed at the next start; the `.b5r`
//!   is never touched by its points.

use std::collections::{BTreeSet, HashMap, HashSet};
use std::fmt;
use std::fs;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, AtomicUsize, Ordering};
use std::sync::mpsc;
use std::sync::{Arc, Mutex};
use std::time::Duration;

use sha2::{Digest, Sha256};

use crate::proto::lobby::{ReplayItem, ReplayPlayer, ENGINES};
use crate::proto::wire::ds_slots_ok;
use crate::spect_wire::*;
use crate::splr;

/// First bytes of a stored file of format 1 (B5-1; read, listed and served, never written any more).
pub const MAGIC: &[u8; 8] = b"BLT2SRP1";
/// B5-FMT2: first bytes of a stored file of format 2 (what the server writes since 3.5's B5-FMT2): then a space, the
/// header JSON and LF, exactly as format 1. Format 2 = format 1's records with ONE stable virtual MAC per device for the
/// whole relay room ([`stable_mac`]) and a versioned header (`rev`, `key`).
pub const MAGIC2: &[u8; 8] = b"BLT2SRP2";
/// The header revision this server writes in a format-2 file. A revision only ADDS keys (a reader ignores keys it does not
/// know); what decides whether an app may play a file is `key` (+ the key's own field), so a later compatibility key
/// (REPLAY-SIMID) is a new `key` value and a new revision, never a third format.
pub const HEADER_REV: u32 = 1;
/// GEC-1: the header revision of a file whose `players` also names the newcomers who joined the match (a seat taken at a
/// round start: BOT-1 / GEC-1). Additive (every rev-1 reader reads the list as it is); a file without one keeps rev 1.
pub const HEADER_REV_JOINED: u32 = 2;
/// The compatibility key of a format-2 header rev 1: `watch` (the match parent's watch8), checked exactly as in format 1.
pub const KEY_WATCH8: &str = "watch8";
/// REPLAY-SIMID: the header revision that may carry the simulation key, and that key: `sim` (the match parent's sim8, 16 hex)
/// against the app's own sim8 (`docs/v35/REPLAY-SIMID.md`). A rev-1 reader refuses it as "of another build".
pub const HEADER_REV_SIM: u32 = 2;
/// MERGE-GEC-1: [`HEADER_REV_JOINED`] and [`HEADER_REV_SIM`] are the SAME rev 2: a rev-2 header may carry the newcomers in
/// `players` (GEC-1), the key "sim8" with `sim` (REPLAY-SIMID), or both; rev 2 is written when either is present.
const _: () = assert!(HEADER_REV_JOINED == HEADER_REV_SIM);
pub const KEY_SIM8: &str = "sim8";
/// Header line (magic, space, JSON, LF) at most.
pub const HEADER_MAX: usize = 4096;
/// File name suffix (`<64 hex>.b5r`).
pub const SUFFIX: &str = ".b5r";
/// Record type of the trailer (`0x00`, length 32, SHA-256 of every byte before it).
pub const TRAILER: u8 = 0x00;
/// Bytes of one download part (sent as hex, so a part answer stays below the lobby's 32 KiB response cap).
pub const PART_MAX: usize = 12 * 1024;
/// Items per list page (24 worst-case items are < 24 KiB of JSON).
pub const PAGE_ITEMS: usize = 24;
/// The match id's set window [64, 664) (B5 design §3): a session needs at least 664 sets (about 11 s) to be stored.
pub const ID_WIN_FROM: u32 = 64;
pub const ID_WIN_TO: u32 = 664;
pub const MIN_SETS: u32 = ID_WIN_TO;
/// Defaults of the caps (ruling 143: 90 days, 2 GB).
pub const MAX_AGE_DAYS_DEFAULT: u64 = 90;
pub const MAX_BYTES_DEFAULT: u64 = 2048 << 20;
pub const MAX_FILES_DEFAULT: usize = 10_000;
/// One file at most: 8 MiB (B5-FMT2, owner 23 Nov 2026; B5-1 had 4 MiB). About 90 min of dense 8-player input (SEY-3:
/// 5.4 MB per hour), ~140 min at the B5 design's 60 KiB per minute for 8 humans; real matches measured 50-300 KB.
pub const FILE_MAX_DEFAULT: u64 = 8 << 20;
/// B5-FMT2: ONE byte budget for every capture in flight, shared by the relay (captures parked between two relay-loop
/// drains, `relay::b5`) and the writer queue (incl. the capture being written): a capture of the largest file (8 MiB) fits,
/// and the worst case stays what the memory budget counts (docs/v35/B5-FMT2.md §4: ~12 MiB of captures + the index).
/// B5-1 had two separate 4 MiB budgets (8 MiB in all). Beyond it a recording is dropped (counted), nothing ever waits.
pub const INFLIGHT_BYTES_MAX: usize = 12 << 20;
/// The writer queue's own byte cap = the shared in-flight budget (kept under its B5-1 name for the tests and tools).
pub const QUEUE_BYTES_MAX: usize = INFLIGHT_BYTES_MAX;
pub const QUEUE_ITEMS_MAX: usize = 64;
/// The download budget of the whole server (stays on with `--abuse off`, B5 design REV-2): a burst and a refill.
pub const DL_BURST_BYTES: f64 = (4 << 20) as f64;
pub const DL_BYTES_PER_S: f64 = (512 << 10) as f64;
/// The writer rescans the folder (files the owner's tool removed) and sweeps (age) this often.
pub const RESCAN_SECS: u64 = 60;
pub const SWEEP_SECS: u64 = 3600;
/// How a capture ended.
pub const END_CLOSE: u8 = 1;
pub const END_ROOM_CLOSED: u8 = 2;

/// Setup block layout (the constants below): 8 entries (two bytes, the name, a friend
/// token), then members, rule and seed.
pub const SETUP_ENTRY: usize = 0x24;
pub const SETUP_NAME_OFF: usize = 0x02;
pub const SETUP_NAME_UNITS: usize = 11;
pub const SETUP_TOKEN_OFF: usize = 0x18;
pub const SETUP_TOKEN_LEN: usize = 0x0C;
pub const SETUP_MEMBERS_OFF: usize = 0x120;
pub const SETUP_RULE_OFF: usize = 0x122;
pub const SETUP_SEED_OFF: usize = 0x124;

// ------------------------------------------------------------------ sanitising (SEY §13: never to disk)

/// Zero the eight friend tokens of a setup block (a block of another size is left alone: the relay only keeps 296-byte
/// blocks).
pub fn sanitize_setup(block: &mut [u8]) {
    if block.len() != SETUP_BYTES {
        return;
    }
    for aid in 0..8 {
        let o = SETUP_ENTRY * aid + SETUP_TOKEN_OFF;
        block[o..o + SETUP_TOKEN_LEN].fill(0);
    }
}

/// The virtual MAC a FORMAT-1 association table carries for `aid` (locally administered, unicast; the same for every
/// stored match). Format 2 uses [`stable_mac`]; this one is only the fallback for a MAC the relay could not map.
pub fn virtual_mac(kind: u8, aid: u8) -> [u8; 6] {
    [0x02, 0x00, 0xB5, 0x00, kind, aid]
}

/// B5-FMT2: the stable virtual MAC of the `k`-th device (1-based, in the order the relay room first saw its real MAC):
/// `02 00 B5 02 <k hi> <k lo>`, locally administered and unicast. The same device keeps it in the lobby and the match table
/// of every session of the room, so a match whose aids changed after the lobby rebuilds (B5-2 question 4). The real MAC is
/// never stored; the map lives in the relay's memory for the room's life only (`relay::b5`).
pub fn stable_mac(k: u16) -> [u8; 6] {
    [0x02, 0x00, 0xB5, 0x02, (k >> 8) as u8, k as u8]
}

/// A MAC of the [`stable_mac`] namespace (k >= 1).
pub fn is_stable_mac(m: &[u8; 6]) -> bool {
    m[..4] == [0x02, 0x00, 0xB5, 0x02] && (m[4] != 0 || m[5] != 0)
}

/// Every present entry: its 30 info bytes (match SSID, lobby request data) zeroed; its MAC kept when it is a
/// [`stable_mac`] (the relay mapped it), else replaced by [`virtual_mac`] (nothing that reaches the disk can carry a real
/// MAC: the store runs this again on every record it writes).
pub fn sanitize_assoc(a: &mut SpecAssoc) {
    for t in &mut a.tables {
        for aid in 0..8u8 {
            if t.aid_mask & (1 << aid) != 0 {
                let mac = t.entries[aid as usize].0;
                let mac = if is_stable_mac(&mac) { mac } else { virtual_mac(t.kind, aid) };
                t.entries[aid as usize] = (mac, [0u8; 30]);
            }
        }
    }
}

/// B5-FMT2: the relay's half of [`sanitize_assoc`]: every present entry's real MAC becomes the stable virtual MAC of that
/// device in this room (`map`: the real MACs in first-seen order; a new one is appended while the map holds fewer than
/// [`STABLE_MACS_MAX`]), the info bytes are zeroed. A MAC beyond the cap gets the format-1 [`virtual_mac`] (counted by the
/// caller through the returned number of such entries).
pub fn sanitize_assoc_stable(a: &mut SpecAssoc, map: &mut Vec<[u8; 6]>) -> usize {
    let mut overflow = 0;
    for t in &mut a.tables {
        for aid in 0..8u8 {
            if t.aid_mask & (1 << aid) == 0 {
                continue;
            }
            let real = t.entries[aid as usize].0;
            let k = match map.iter().position(|m| *m == real) {
                Some(i) => Some(i),
                None if map.len() < STABLE_MACS_MAX => {
                    map.push(real);
                    Some(map.len() - 1)
                }
                None => None,
            };
            let mac = match k {
                Some(i) => stable_mac(i as u16 + 1),
                None => {
                    overflow += 1;
                    virtual_mac(t.kind, aid)
                }
            };
            t.entries[aid as usize] = (mac, [0u8; 30]);
        }
    }
    overflow
}

/// Devices one relay room maps to stable virtual MACs at most (8 bytes each in the relay's memory).
pub const STABLE_MACS_MAX: usize = 256;

/// The players of a setup block, as the game shows them: (aid, name) of every member, the name cleaned like a lobby
/// player name (control characters out, at most 10 characters).
pub fn setup_players(block: &[u8]) -> Vec<ReplayPlayer> {
    if block.len() != SETUP_BYTES {
        return Vec::new();
    }
    let members = block[SETUP_MEMBERS_OFF] | 1;
    let mut out = Vec::new();
    for aid in 0..8u8 {
        if members & (1 << aid) == 0 {
            continue;
        }
        let o = SETUP_ENTRY * aid as usize + SETUP_NAME_OFF;
        let units: Vec<u16> = (0..SETUP_NAME_UNITS)
            .map(|i| u16::from_le_bytes([block[o + 2 * i], block[o + 2 * i + 1]]))
            .take_while(|u| *u != 0)
            .collect();
        let raw = String::from_utf16_lossy(&units);
        out.push(ReplayPlayer { aid, name: crate::lobby::clean_name(&raw) });
    }
    out
}

/// GEC-1: the setup block's players plus the newcomers' seats (an aid the block names keeps its entry), aid order.
pub fn with_joined(mut players: Vec<ReplayPlayer>, joined: &[ReplayPlayer]) -> Vec<ReplayPlayer> {
    for j in joined {
        if j.aid < 8 && !players.iter().any(|p| p.aid == j.aid) {
            players.push(ReplayPlayer { aid: j.aid, name: crate::lobby::clean_name(&j.name) });
        }
    }
    players.sort_by_key(|p| p.aid);
    players
}

/// match_id (B5 addendum §B.3) = SHA-256("blt2-match 1" ‖ u32le ds_epoch ‖ u8 members ‖ u16le rule ‖ u32le seed ‖
/// W), W = SHA-256 of the canonical serialisation (`splr::Set::canonical`) of the sets n = 64 .. 663.
pub fn match_id(ds_epoch: u32, block: &[u8], window: &[u8; 32]) -> [u8; 32] {
    let mut h = Sha256::new();
    h.update(b"blt2-match 1");
    h.update(ds_epoch.to_le_bytes());
    if block.len() == SETUP_BYTES {
        h.update([block[SETUP_MEMBERS_OFF]]);
        h.update(&block[SETUP_RULE_OFF..SETUP_RULE_OFF + 2]);
        h.update(&block[SETUP_SEED_OFF..SETUP_SEED_OFF + 4]);
    } else {
        h.update([0u8; 7]);
    }
    h.update(window);
    h.finalize().into()
}

// ------------------------------------------------------------------ what the relay hands over

/// One closed (or cut-off) DataSharing session of a watchable room, sanitised, as the relay's store held it.
#[derive(Clone, Debug)]
pub struct Capture {
    /// first_n 0; live_n is set when the file is written
    pub open: SpecOpen,
    /// SPEC_ASSOC / SPEC_SETUP / SPEC_SETS / SPEC_EVENT in the lane's order (§5.4); SETS live_n 0 here
    pub records: Vec<SpectRecord>,
    /// the newest composed set of the session
    pub last_n: Option<u32>,
    /// [`END_CLOSE`] (the session's CLOSE event is the last record) or [`END_ROOM_CLOSED`] (no CLOSE)
    pub end: u8,
    /// the match parent's watch8 (SetSpect)
    pub watch8: [u8; 8],
    /// REPLAY-SIMID: the match parent's sim8 (SetSpectSim), None when it sent none: the file is then keyed by watch8 (rev 1)
    pub sim8: Option<[u8; 8]>,
    /// the relay store's byte count of the session (the queue's accounting)
    pub bytes: usize,
    /// GEC-1 (BOT1-4 / MB5-1): the newcomers who played a seat of this match from a round start on (aid, name: the
    /// lobby's names), added to the header's `players` (header rev [`HEADER_REV_JOINED`]); empty = the file before GEC-1
    pub joined: Vec<ReplayPlayer>,
    /// 3.6 DURUM-TEKRAR / G-SUNUCU-NOKTA: the relay room whose point stream this capture finishes (the points went to
    /// the writer before it, [`PointMsg`]); stored beside the `.b5r` as `<id>.b5p` ([`crate::replay_points`]), never
    /// inside it. None = no `.b5p` (the default).
    pub points_room: Option<u32>,
    /// 3.6 G-ONE-CIKAN: the voice activity markers of the session (set n, aids talking from it on; `relay_b5`), stored
    /// beside the `.b5r` as `<id>.b5t` ([`crate::replay_talk`]), never inside it. Empty = no `.b5t`.
    pub talk: Vec<(u32, u8)>,
}

/// G-SUNUCU-NOKTA: a round point of a recorded session on its way to the writer, or the end of a room's stream without
/// a capture (the session was not recorded, a new session began).
#[derive(Clone, Debug)]
pub enum PointMsg {
    Point { room: u32, point: crate::replay_points::PointBox },
    Abort { room: u32 },
}

/// A room's point stream idle this long (no point, no capture: a lost end) is dropped by the hourly sweep.
pub const STREAM_IDLE_SECS: u64 = 6 * 3600;
/// Point messages the writer queue holds (bytes count with the captures' against [`QUEUE_BYTES_MAX`]).
pub const POINT_QUEUE_ITEMS: usize = 1024;

// ------------------------------------------------------------------ the set stream walk

/// Streaming check of a session's sets: SPLR decoded record by record (reset at CHUNK_START or a chunk change, as a
/// spectator does), consecutive from 0, the session's epoch and data_len, the slot rules; SHA-256 of every set and of
/// the id window. Memory: one record's sets.
pub struct SetWalk {
    dec: splr::Decoder,
    chunk: Option<u32>,
    epoch: u32,
    data_len: u16,
    next_n: u32,
    all: Sha256,
    win: Sha256,
    prefix_upto: Option<u32>,
    prefix: Sha256,
    prefix_hash: Option<[u8; 32]>,
    buf: Vec<splr::Set>,
    canon: Vec<u8>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WalkResult {
    pub sets: u32,
    pub all: [u8; 32],
    /// SHA-256 of sets 64..663 (None with fewer than 664 sets)
    pub window: Option<[u8; 32]>,
    /// SHA-256 of the first `prefix_upto` sets, if asked and reached
    pub prefix: Option<[u8; 32]>,
}

impl SetWalk {
    pub fn new(open: &SpecOpen, prefix_upto: Option<u32>) -> Self {
        let mut s = SetWalk {
            dec: splr::Decoder::new(),
            chunk: None,
            epoch: open.ds_epoch,
            data_len: open.data_len,
            next_n: 0,
            all: Sha256::new(),
            win: Sha256::new(),
            prefix_upto,
            prefix: Sha256::new(),
            prefix_hash: None,
            buf: Vec::new(),
            canon: Vec::new(),
        };
        if prefix_upto == Some(0) {
            s.prefix_hash = Some(Sha256::new().finalize().into());
        }
        s
    }

    pub fn push(&mut self, s: &SpecSets) -> Result<(), String> {
        if s.ds_epoch != self.epoch {
            return Err(format!("SPEC_SETS of epoch {} in session {}", s.ds_epoch, self.epoch));
        }
        if s.codec != CODEC_SPLR1 {
            return Err(format!("codec {}", s.codec));
        }
        if s.first_n != self.next_n {
            return Err(format!("gap: sets from {} after {}", s.first_n, self.next_n));
        }
        let chunk = s.first_n / CHUNK_SETS;
        if s.flags & sets_flags::CHUNK_START != 0 || self.chunk != Some(chunk) {
            self.dec.reset();
        }
        self.chunk = Some(chunk);
        self.buf.clear();
        if let Err(e) = self.dec.decode(&s.data, s.count as usize, &mut self.buf) {
            self.chunk = None;
            return Err(format!("SPLR decode at {}: {:?}", s.first_n, e));
        }
        for x in &self.buf {
            if x.epoch != self.epoch || x.n != self.next_n {
                return Err(format!("set {}/{} where {} was due", x.epoch, x.n, self.next_n));
            }
            if x.data_len != self.data_len || (x.bitmap != 0 && !ds_slots_ok(x.bitmap, x.data_len)) {
                return Err(format!("set {} breaks the slot rules", x.n));
            }
            self.canon.clear();
            x.canonical(&mut self.canon);
            self.all.update(&self.canon);
            if (ID_WIN_FROM..ID_WIN_TO).contains(&x.n) {
                self.win.update(&self.canon);
            }
            if let Some(k) = self.prefix_upto {
                if x.n < k {
                    self.prefix.update(&self.canon);
                    if x.n + 1 == k {
                        self.prefix_hash = Some(std::mem::take(&mut self.prefix).finalize().into());
                    }
                }
            }
            self.next_n += 1;
        }
        Ok(())
    }

    pub fn finish(self) -> WalkResult {
        let window = (self.next_n >= ID_WIN_TO).then(|| self.win.finalize().into());
        WalkResult { sets: self.next_n, all: self.all.finalize().into(), window, prefix: self.prefix_hash }
    }
}

// ------------------------------------------------------------------ the file

fn is_zero(v: &u32) -> bool {
    *v == 0
}

/// The header line's JSON (B5 addendum §B.2; format 2: §B.8). Format 1 has neither `rev` nor `key` (both absent = 0 / "").
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct ReplayHeader {
    pub format: u32,
    /// B5-FMT2: the header revision of a format-2 file (>= 1; additive: a reader ignores keys it does not know)
    #[serde(default, skip_serializing_if = "is_zero")]
    pub rev: u32,
    /// B5-FMT2: what an app compares to decide that it may play the file: "watch8" (rev 1) = the `watch` field
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub key: String,
    pub match_id: String,
    pub created_unix: u64,
    pub ds_epoch: u32,
    pub sets: u32,
    pub duration_ms: u64,
    pub sets_sha256: String,
    pub players: Vec<ReplayPlayer>,
    pub watch: String,
    /// REPLAY-SIMID (rev 2, key "sim8"): the match parent's sim8, 16 hex; absent in rev 1 and format 1
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub sim: String,
    pub engine: String,
    /// "close" | "room_closed"
    pub end: String,
    /// records in the file (trailer not counted)
    pub records: u32,
    /// 3.7 P-YEREL (B5_PROTOCOL §B.9): an UPLOADED match: where it was played, [`SRC_LAN`] (a LAN room's host) or [`SRC_PARTY`].
    /// Absent = the server recorded it itself (every file before 3.7, byte for byte).
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub src: String,
    /// 3.7 P-YEREL: the uploader's name as the app sent it (cleaned like a lobby name); absent when empty or not uploaded
    #[serde(default, skip_serializing_if = "String::is_empty")]
    pub by: String,
}

/// 3.7 P-YEREL: the `src` values of an uploaded file (§B.9).
pub const SRC_LAN: &str = "lan";
pub const SRC_PARTY: &str = "party";

/// 3.7 P-YEREL: what the server writes into the header of an uploaded match (`src`, `by`); never part of the match id.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct UploadMeta {
    pub src: String,
    pub by: String,
}

/// Why a capture is not stored.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Refuse {
    NoSetup,
    TooShort(u32),
    Bad(String),
    TooLarge(u64),
}

pub struct Built {
    pub id: [u8; 32],
    pub header: ReplayHeader,
    pub bytes: Vec<u8>,
    pub walk: WalkResult,
}

/// A capture checked and measured, ready to be written ([`write_records`]).
pub struct Prepared {
    pub id: [u8; 32],
    pub header: ReplayHeader,
    /// the header line (magic, space, JSON, LF)
    pub head: Vec<u8>,
    /// the file's exact size
    pub size: u64,
    pub walk: WalkResult,
}

pub fn duration_ms(sets: u32) -> u64 {
    (sets as f64 * 1000.0 / crate::DS_FRAME_HZ).round() as u64
}

fn engine_name(e: u8) -> String {
    ENGINES.get(e as usize).map_or_else(|| "jit-a64".to_string(), |s| s.to_string())
}

/// The k-th record of the file (k = 0: SPEC_OPEN), as it is stored: live_n = the last set, the setup block and the
/// association tables sanitised (the relay did it already; again here, so nothing that reaches the disk can carry
/// them).
fn stored_record(cap: &Capture, k: usize, last_n: u32) -> SpectRecord {
    if k == 0 {
        return SpectRecord::Open(SpecOpen { first_n: 0, live_n: last_n, spec_flags: 0, ..cap.open.clone() });
    }
    match &cap.records[k - 1] {
        SpectRecord::Sets(s) => SpectRecord::Sets(SpecSets { live_n: last_n, ..s.clone() }),
        SpectRecord::Setup(s) => {
            let mut s = s.clone();
            sanitize_setup(&mut s.block);
            SpectRecord::Setup(s)
        }
        SpectRecord::Assoc(a) => {
            let mut a = a.clone();
            sanitize_assoc(&mut a);
            SpectRecord::Assoc(a)
        }
        other => other.clone(),
    }
}

/// Pass 1 over a capture (no copy of it): the set stream checked, the id, the header, the exact size; every record
/// encoded once and passed through the members' strict spectator decoder (a record the reader would refuse is never
/// written).
pub fn prepare(cap: &Capture, created_unix: u64) -> Result<Prepared, Refuse> {
    prepare_with(cap, created_unix, None)
}

/// [`prepare`] with the header of an uploaded match (3.7 P-YEREL: `src`, `by`; None = the server's own recording).
pub fn prepare_with(cap: &Capture, created_unix: u64, up: Option<&UploadMeta>) -> Result<Prepared, Refuse> {
    let mut walk = SetWalk::new(&cap.open, None);
    let mut first_setup: Option<&[u8]> = None;
    for r in &cap.records {
        match r {
            SpectRecord::Sets(s) => walk.push(s).map_err(Refuse::Bad)?,
            SpectRecord::Setup(s) if first_setup.is_none() => first_setup = Some(&s.block),
            SpectRecord::Setup(_) | SpectRecord::Assoc(_) | SpectRecord::Event(_) => {}
            _ => return Err(Refuse::Bad("record type".into())),
        }
    }
    let w = walk.finish();
    let Some(block) = first_setup else { return Err(Refuse::NoSetup) };
    if w.sets < MIN_SETS {
        return Err(Refuse::TooShort(w.sets));
    }
    let window = w.window.expect("sets >= 664");
    let id = match_id(cap.open.ds_epoch, block, &window);
    let last_n = w.sets - 1;
    let header = ReplayHeader {
        format: 2,
        // REPLAY-SIMID + GEC-1 (MERGE-GEC-1): rev 2 when the parent sent its sim8 OR a newcomer joined (one rev 2 carries
        // both); the key is "sim8" only with a sim8, otherwise "watch8"; neither = rev 1 / "watch8", byte for byte
        rev: if cap.sim8.is_some() || !cap.joined.is_empty() { HEADER_REV_SIM } else { HEADER_REV },
        key: if cap.sim8.is_some() { KEY_SIM8.into() } else { KEY_WATCH8.into() },
        match_id: crate::util::hex(&id),
        created_unix,
        ds_epoch: cap.open.ds_epoch,
        sets: w.sets,
        duration_ms: duration_ms(w.sets),
        sets_sha256: crate::util::hex(&w.all),
        players: with_joined(setup_players(block), &cap.joined),
        watch: crate::util::hex(&cap.watch8),
        sim: cap.sim8.map(|s| crate::util::hex(&s)).unwrap_or_default(),
        engine: engine_name(cap.open.host_engine),
        end: if cap.end == END_CLOSE { "close".into() } else { "room_closed".into() },
        records: 1 + cap.records.len() as u32,
        src: up.map(|u| u.src.clone()).unwrap_or_default(),
        by: up.map(|u| u.by.clone()).unwrap_or_default(),
    };
    let json = serde_json::to_string(&header).map_err(|e| Refuse::Bad(e.to_string()))?;
    if MAGIC2.len() + 2 + json.len() > HEADER_MAX {
        return Err(Refuse::Bad("header too long".into()));
    }
    let mut head = Vec::with_capacity(json.len() + 10);
    head.extend_from_slice(MAGIC2);
    head.push(b' ');
    head.extend_from_slice(json.as_bytes());
    head.push(b'\n');
    let mut size = head.len() as u64 + 35;
    for k in 0..=cap.records.len() {
        let r = stored_record(cap, k, last_n);
        let body = r.encode_body();
        if body.len() > u16::MAX as usize || SpectRecord::decode_body(r.rtype(), &body).as_ref() != Ok(&r) {
            return Err(Refuse::Bad(format!("record {} does not round-trip", r.rtype())));
        }
        size += 3 + body.len() as u64;
    }
    Ok(Prepared { id, header, head, size, walk: w })
}

/// Pass 2: the file into `out` (the header line, every record, the trailer). Returns the trailer's SHA-256 (of every
/// byte before the trailer).
pub fn write_records<W: Write>(cap: &Capture, p: &Prepared, out: &mut W) -> io::Result<[u8; 32]> {
    let mut h = Sha256::new();
    let put = |out: &mut W, b: &[u8], h: &mut Sha256| -> io::Result<()> {
        h.update(b);
        out.write_all(b)
    };
    put(out, &p.head, &mut h)?;
    let last_n = p.header.sets - 1;
    for k in 0..=cap.records.len() {
        let r = stored_record(cap, k, last_n);
        let body = r.encode_body();
        let mut hdr = [r.rtype(), 0, 0];
        hdr[1..].copy_from_slice(&(body.len() as u16).to_le_bytes());
        put(out, &hdr, &mut h)?;
        put(out, &body, &mut h)?;
    }
    let sha: [u8; 32] = h.finalize().into();
    out.write_all(&[TRAILER, 32, 0])?;
    out.write_all(&sha)?;
    Ok(sha)
}

/// The stored file of a capture in memory (tools and tests; the store streams it to disk instead).
pub fn build_file(cap: &Capture, created_unix: u64) -> Result<Built, Refuse> {
    let p = prepare(cap, created_unix)?;
    let mut bytes = Vec::with_capacity(p.size as usize);
    write_records(cap, &p, &mut bytes).map_err(|e| Refuse::Bad(e.to_string()))?;
    debug_assert_eq!(bytes.len() as u64, p.size);
    Ok(Built { id: p.id, header: p.header, bytes, walk: p.walk })
}

/// A whole stored file, checked strictly (magic, header, every record through the strict decoder, the allowlist
/// OPEN first then ASSOC / SETUP / SETS / EVENT of the same epoch, the SPLR stream, the header's counts and hashes,
/// the trailer, nothing after it). For tools, tests and the apps' reference; the server itself only checks the header
/// and the trailer when it loads a file.
#[derive(Clone, Debug)]
pub struct ParsedFile {
    pub header: ReplayHeader,
    pub records: Vec<SpectRecord>,
    pub sha256: [u8; 32],
}

pub fn parse_file(b: &[u8]) -> Result<ParsedFile, String> {
    let (header, body_at) = parse_header(b)?;
    if b.len() < body_at + 35 {
        return Err("short".into());
    }
    let tr = b.len() - 35;
    if b[tr] != TRAILER || u16::from_le_bytes([b[tr + 1], b[tr + 2]]) != 32 {
        return Err("no trailer".into());
    }
    let sha: [u8; 32] = Sha256::digest(&b[..tr]).into();
    if b[tr + 3..] != sha {
        return Err("trailer sha256".into());
    }
    let mut records = Vec::new();
    let mut p = body_at;
    while p < tr {
        if p + 3 > tr {
            return Err("cut record".into());
        }
        let t = b[p];
        let len = u16::from_le_bytes([b[p + 1], b[p + 2]]) as usize;
        if p + 3 + len > tr {
            return Err("cut record".into());
        }
        if !matches!(t, srt::SPEC_OPEN | srt::SPEC_SETUP | srt::SPEC_SETS | srt::SPEC_EVENT | srt::SPEC_ASSOC) {
            return Err(format!("record type {:#04x} not allowed", t));
        }
        let r = SpectRecord::decode_body(t, &b[p + 3..p + 3 + len]).map_err(|e| format!("record at {}: {:?}", p, e))?;
        records.push(r);
        p += 3 + len;
    }
    let Some(SpectRecord::Open(open)) = records.first() else { return Err("first record is not SPEC_OPEN".into()) };
    if open.first_n != 0 || open.codec != CODEC_SPLR1 {
        return Err("SPEC_OPEN first_n / codec".into());
    }
    let mut walk = SetWalk::new(open, None);
    for r in &records[1..] {
        let e = match r {
            SpectRecord::Sets(s) => {
                walk.push(s)?;
                s.ds_epoch
            }
            SpectRecord::Setup(s) => s.ds_epoch,
            SpectRecord::Assoc(a) => a.ds_epoch,
            SpectRecord::Event(e) => e.ds_epoch,
            _ => return Err("a second SPEC_OPEN".into()),
        };
        if e != open.ds_epoch {
            return Err("record of another epoch".into());
        }
    }
    let w = walk.finish();
    if w.sets != header.sets || crate::util::hex(&w.all) != header.sets_sha256 || header.records as usize != records.len() {
        return Err("header counts / sets_sha256".into());
    }
    if open.live_n.wrapping_add(1) != w.sets || header.ds_epoch != open.ds_epoch {
        return Err("SPEC_OPEN live_n / epoch".into());
    }
    Ok(ParsedFile { header, records, sha256: sha })
}

/// Magic, header JSON and the offset of the first record. Both formats: `BLT2SRP1` + `"format":1` (no `rev`, no `key`)
/// and `BLT2SRP2` + `"format":2` with `rev` >= 1 and the key "watch8" (a key this server does not know: refused).
pub fn parse_header(b: &[u8]) -> Result<(ReplayHeader, usize), String> {
    if b.len() < MAGIC.len() + 2 || b[MAGIC.len()] != b' ' {
        return Err("magic".into());
    }
    let format = if &b[..MAGIC.len()] == MAGIC {
        1
    } else if &b[..MAGIC2.len()] == MAGIC2 {
        2
    } else {
        return Err("magic".into());
    };
    let lim = b.len().min(HEADER_MAX);
    let Some(nl) = b[..lim].iter().position(|c| *c == b'\n') else { return Err("header line".into()) };
    let json = std::str::from_utf8(&b[MAGIC.len() + 1..nl]).map_err(|_| "header utf-8".to_string())?;
    let h: ReplayHeader = serde_json::from_str(json).map_err(|e| format!("header json: {e}"))?;
    if h.format != format || !id_valid(&h.match_id) || h.sets < MIN_SETS {
        return Err("header fields".into());
    }
    // REPLAY-SIMID: rev >= 2 may name the key "sim8" (its `sim` = 16 hex); format 1 and the key "watch8" keep their rule
    let sim_ok = h.sim.len() == 16 && h.sim.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b));
    let versioned_ok = if format == 1 {
        h.rev == 0 && h.key.is_empty() && h.sim.is_empty()
    } else {
        (h.rev >= 1 && h.key == KEY_WATCH8) || (h.rev >= HEADER_REV_SIM && h.key == KEY_SIM8 && sim_ok)
    };
    if !versioned_ok {
        return Err("header rev / key".into());
    }
    // 3.7 P-YEREL: `src` names one of the known places, `by` comes only with it (format 2 only)
    let src_ok = (h.src.is_empty() && h.by.is_empty()) || (format == 2 && (h.src == SRC_LAN || h.src == SRC_PARTY) && h.by.chars().count() <= 64);
    if !src_ok {
        return Err("header src / by".into());
    }
    Ok((h, nl + 1))
}

/// Decoded sets of a parsed file (tools and tests: holds every set in memory).
pub fn decode_sets(records: &[SpectRecord]) -> Result<Vec<splr::Set>, String> {
    let mut dec = splr::Decoder::new();
    let mut chunk = None;
    let mut out = Vec::new();
    for r in records {
        if let SpectRecord::Sets(s) = r {
            let c = s.first_n / CHUNK_SETS;
            if s.flags & sets_flags::CHUNK_START != 0 || chunk != Some(c) {
                dec.reset();
            }
            chunk = Some(c);
            dec.decode(&s.data, s.count as usize, &mut out).map_err(|e| format!("{e:?}"))?;
        }
    }
    Ok(out)
}

/// 3.7 P-YEREL (§B.9): the capture of an uploaded file that passed [`parse_file`]: its records as they are (the store's
/// [`prepare`] checks the set stream, sanitises the setup block and the tables again and computes the id and the header
/// itself; nothing of the uploaded header but `watch`, `sim`, `end` and the newcomers' names is used).
pub fn capture_of_upload(pf: &ParsedFile, file_bytes: usize) -> Result<Capture, String> {
    let Some(SpectRecord::Open(open)) = pf.records.first() else { return Err("first record".into()) };
    let h = &pf.header;
    let hex8 = |s: &str| -> Option<[u8; 8]> {
        (s.len() == 16 && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))).then_some(())?;
        crate::util::unhex(s)?.try_into().ok()
    };
    let watch8 = hex8(&h.watch).ok_or("watch")?;
    let sim8 = if h.key == KEY_SIM8 { Some(hex8(&h.sim).ok_or("sim")?) } else { None };
    let end = match h.end.as_str() {
        "close" => END_CLOSE,
        "room_closed" => END_ROOM_CLOSED,
        _ => return Err("end".into()),
    };
    let records: Vec<SpectRecord> = pf.records[1..]
        .iter()
        .map(|r| match r {
            SpectRecord::Sets(s) => SpectRecord::Sets(SpecSets { live_n: 0, ..s.clone() }),
            other => other.clone(),
        })
        .collect();
    let block = records.iter().find_map(|r| if let SpectRecord::Setup(s) = r { Some(s.block.clone()) } else { None });
    // GEC-1's newcomers: the header's players that the first setup block does not name (at most 8, aid 1..7)
    let base = block.as_deref().map(setup_players).unwrap_or_default();
    let joined: Vec<ReplayPlayer> =
        h.players.iter().filter(|p| p.aid >= 1 && p.aid <= 7 && !base.iter().any(|b| b.aid == p.aid)).take(8).cloned().collect();
    Ok(Capture {
        open: open.clone(),
        records,
        last_n: h.sets.checked_sub(1),
        end,
        watch8,
        sim8,
        bytes: file_bytes,
        joined,
        points_room: None,
        talk: Vec::new(),
    })
}

/// 64 lower-case hex digits.
pub fn id_valid(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn id_of(s: &str) -> Option<[u8; 32]> {
    if !id_valid(s) {
        return None;
    }
    crate::util::unhex(s)?.try_into().ok()
}

// ------------------------------------------------------------------ the store

#[derive(Clone, Debug)]
pub struct StoreConfig {
    pub dir: PathBuf,
    pub max_age_days: u64,
    pub max_bytes: u64,
    pub max_files: usize,
    pub file_max: u64,
    /// download budget (bytes): burst, refill per second
    pub dl_burst: f64,
    pub dl_per_s: f64,
    /// 3.6 DURUM-TEKRAR (`--replay-points on|off`, default off): the relay keeps the round points for `<id>.b5p`
    pub points: bool,
}

impl StoreConfig {
    pub fn new(dir: PathBuf) -> Self {
        StoreConfig {
            dir,
            max_age_days: MAX_AGE_DAYS_DEFAULT,
            max_bytes: MAX_BYTES_DEFAULT,
            max_files: MAX_FILES_DEFAULT,
            file_max: FILE_MAX_DEFAULT,
            dl_burst: DL_BURST_BYTES,
            dl_per_s: DL_BYTES_PER_S,
            points: false,
        }
    }
}

/// One stored file in the index: what the sweep, the dedupe and a download need (about 150 bytes). The list's
/// players, watch and engine are read from the listed files' header lines, so names never sit in the index.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    pub id: [u8; 32],
    pub created_unix: u64,
    pub bytes: u64,
    pub sets: u32,
    pub sets_sha256: [u8; 32],
    /// the file's trailer (SHA-256 of every byte before it)
    pub sha256: [u8; 32],
    /// G-SUNUCU-NOKTA: the `<id>.b5p` beside it (bytes, its trailer's SHA-256), counted in the store's bytes
    pub points: Option<(u64, [u8; 32])>,
    /// 3.7 P-YEREL: an uploaded match (its header has `src`): counted against the uploads' own share too
    pub upload: bool,
}

impl Entry {
    /// the bytes on disk (the `.b5r` and its `.b5p`)
    pub fn disk_bytes(&self) -> u64 {
        self.bytes + self.points.map_or(0, |p| p.0)
    }
}

impl Entry {
    /// accounting for the memory ceiling test
    pub fn approx_heap(&self) -> usize {
        std::mem::size_of::<Entry>()
    }
}

fn hex32(s: &str) -> [u8; 32] {
    id_of(s).unwrap_or([0u8; 32])
}

#[derive(Default)]
struct Index {
    by_id: HashMap<[u8; 32], Entry>,
    /// (created_unix, id): oldest first
    order: BTreeSet<(u64, [u8; 32])>,
    total: u64,
    /// 3.7 P-YEREL: bytes and files of the uploaded matches (a part of `total`)
    up_total: u64,
    up_count: usize,
}

impl Index {
    fn insert(&mut self, e: Entry) {
        self.remove(&e.id);
        self.total += e.disk_bytes();
        if e.upload {
            self.up_total += e.disk_bytes();
            self.up_count += 1;
        }
        self.order.insert((e.created_unix, e.id));
        self.by_id.insert(e.id, e);
    }
    fn remove(&mut self, id: &[u8; 32]) -> Option<Entry> {
        let e = self.by_id.remove(id)?;
        self.order.remove(&(e.created_unix, e.id));
        self.total -= e.disk_bytes();
        if e.upload {
            self.up_total -= e.disk_bytes();
            self.up_count -= 1;
        }
        Some(e)
    }
}

/// Store counters (logged by the writer, read by tests).
#[derive(Default, Debug)]
pub struct StoreCounters {
    pub stored: AtomicU64,
    pub extended: AtomicU64,
    pub exists: AtomicU64,
    pub conflict: AtomicU64,
    pub refused_no_setup: AtomicU64,
    pub refused_short: AtomicU64,
    pub refused_bad: AtomicU64,
    pub refused_large: AtomicU64,
    pub write_errors: AtomicU64,
    pub evicted_age: AtomicU64,
    pub evicted_cap: AtomicU64,
    pub removed_outside: AtomicU64,
    pub loaded: AtomicU64,
    pub bad_files: AtomicU64,
    pub tmp_removed: AtomicU64,
    pub lists: AtomicU64,
    pub parts: AtomicU64,
    pub part_bytes: AtomicU64,
    pub busy: AtomicU64,
    pub not_found: AtomicU64,
    pub bad_requests: AtomicU64,
    /// 3.6 DURUM-TEKRAR: `.b5p` files written, points left out of them, `.b5p` write errors
    pub points_written: AtomicU64,
    pub points_dropped: AtomicU64,
    pub points_errors: AtomicU64,
    /// G-SUNUCU-NOKTA: points appended to a stream, streams dropped (no capture, idle, no room in the store), `.b5p`
    /// files removed because they were bad or had no `.b5r`
    pub points_streamed: AtomicU64,
    pub streams_aborted: AtomicU64,
    pub points_bad_files: AtomicU64,
}

fn inc(c: &AtomicU64) {
    c.fetch_add(1, Ordering::Relaxed);
}

/// What happened to a capture.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Outcome {
    Stored([u8; 32]),
    Extended([u8; 32]),
    Exists([u8; 32]),
    Conflict([u8; 32]),
    Refused(Refuse),
    WriteError(String),
}

/// A download part, or why not.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum PartError {
    Bad,
    NotFound,
    Busy,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Part {
    pub id: String,
    pub offset: u64,
    pub total: u64,
    pub sha256: String,
    pub data: Vec<u8>,
}

pub struct Store {
    pub cfg: StoreConfig,
    index: Mutex<Index>,
    /// G-SUNUCU-NOKTA: per relay room, the point stream being written (and when it last got a point)
    streams: Mutex<HashMap<u32, (crate::replay_points::Stream, std::time::Instant)>>,
    dl: Mutex<(f64, u64)>,
    clock: crate::util::Clock,
    tmp_seq: AtomicU64,
    pub counters: StoreCounters,
    /// 3.7 P-YEREL: one ingest at a time (the writer thread's captures and the lobby's finished uploads)
    gate: Mutex<()>,
    /// 3.7 Z-SUNUCU: the stored matches that have the commentator's lines (`<id>.b5y`, [`SPIKER_SUFFIX`]). A line file appears, goes
    /// and is counted under this one lock: who has seen a file (or its going) reads a count that has it. Lock order: this, then
    /// `index`; never the other way round.
    spiker: Mutex<HashSet<[u8; 32]>>,
}

/// 3.7 Z-SUNUCU: file name suffix of the commentator's lines of a match ([`crate::spiker::LineFile`]), beside its `.b5r`; it goes
/// with it (age, caps, the owner's tool, a recording that replaces an uploaded file) and stays when a longer recording of the
/// same match extends it. At most [`crate::spiker::FILE_MAX`], outside `max_bytes` like the voice markers.
pub const SPIKER_SUFFIX: &str = ".b5y";

impl fmt::Debug for Store {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let (n, b) = self.usage();
        write!(f, "replay_store::Store {{ files: {}, bytes: {} }}", n, b)
    }
}

pub fn unix_now() -> u64 {
    crate::util::unix_ms() / 1000
}

fn file_name(id: &[u8; 32]) -> String {
    format!("{}{}", crate::util::hex(id), SUFFIX)
}

fn mkdir_private(p: &Path) -> io::Result<()> {
    let mut b = fs::DirBuilder::new();
    b.recursive(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        b.mode(0o700);
    }
    b.create(p)
}

/// The header line of a stored file.
fn read_header(path: &Path) -> Result<ReplayHeader, String> {
    let mut f = fs::File::open(path).map_err(|e| e.to_string())?;
    let mut head = Vec::with_capacity(HEADER_MAX);
    (&mut f).take(HEADER_MAX as u64).read_to_end(&mut head).map_err(|e| e.to_string())?;
    parse_header(&head).map(|x| x.0)
}

/// G-SUNUCU-NOKTA: the `<id>.b5p` of a stored id, by its trailer (bytes, SHA-256); a file that is not one of ours for
/// this id is removed (a `.b5p` never stays without its check).
fn load_points(path: &Path, id: &[u8; 32], bad: &AtomicU64) -> Option<(u64, [u8; 32])> {
    if !path.exists() {
        return None;
    }
    match crate::replay_points::read_trailer(path) {
        Some((_, mid, sha, len)) if mid == *id => Some((len, sha)),
        _ => {
            let _ = fs::remove_file(path);
            inc(bad);
            None
        }
    }
}

/// Header and trailer of one file on disk (the quick check at load and rescan).
fn load_entry(path: &Path, id: &[u8; 32]) -> Result<Entry, String> {
    let mut f = fs::File::open(path).map_err(|e| e.to_string())?;
    let len = f.metadata().map_err(|e| e.to_string())?.len();
    let mut head = vec![0u8; HEADER_MAX.min(len as usize)];
    f.read_exact(&mut head).map_err(|e| e.to_string())?;
    let (h, body_at) = parse_header(&head)?;
    if h.match_id != crate::util::hex(id) {
        return Err("id differs from the file name".into());
    }
    if len < body_at as u64 + 35 {
        return Err("short".into());
    }
    let mut tr = [0u8; 35];
    f.seek(SeekFrom::Start(len - 35)).map_err(|e| e.to_string())?;
    f.read_exact(&mut tr).map_err(|e| e.to_string())?;
    if tr[0] != TRAILER || u16::from_le_bytes([tr[1], tr[2]]) != 32 {
        return Err("trailer".into());
    }
    Ok(Entry {
        id: *id,
        created_unix: h.created_unix,
        bytes: len,
        sets: h.sets,
        sets_sha256: hex32(&h.sets_sha256),
        sha256: tr[3..].try_into().unwrap(),
        points: None,
        upload: !h.src.is_empty(),
    })
}

impl Store {
    /// Open (create) the folder, remove leftover temporary files, load every stored file, then sweep.
    pub fn open(cfg: StoreConfig) -> io::Result<Arc<Store>> {
        mkdir_private(&cfg.dir)?;
        mkdir_private(&cfg.dir.join("tmp"))?;
        let s = Arc::new(Store {
            cfg,
            index: Mutex::new(Index::default()),
            streams: Mutex::new(HashMap::new()),
            dl: Mutex::new((0.0, 0)),
            clock: crate::util::Clock::new(),
            tmp_seq: AtomicU64::new(0),
            counters: StoreCounters::default(),
            gate: Mutex::new(()),
            spiker: Mutex::new(HashSet::new()),
        });
        if let Ok(rd) = fs::read_dir(s.cfg.dir.join("tmp")) {
            for e in rd.flatten() {
                let name = e.file_name();
                if name.to_string_lossy().ends_with(".part") && fs::remove_file(e.path()).is_ok() {
                    inc(&s.counters.tmp_removed);
                }
            }
        }
        s.rescan();
        s.sweep(unix_now());
        Ok(s)
    }

    /// (files, bytes) in the store.
    pub fn usage(&self) -> (usize, u64) {
        let ix = self.index.lock().unwrap();
        (ix.by_id.len(), ix.total)
    }

    /// Index memory (the ceiling test).
    pub fn index_heap(&self) -> usize {
        let ix = self.index.lock().unwrap();
        ix.by_id.values().map(|e| e.approx_heap() + 32 + 8 + 32 + 40).sum()
    }

    pub fn entry(&self, id: &[u8; 32]) -> Option<Entry> {
        self.index.lock().unwrap().by_id.get(id).cloned()
    }

    fn path_of(&self, id: &[u8; 32]) -> PathBuf {
        self.cfg.dir.join(file_name(id))
    }

    /// Bring the index in line with the folder: files that went (the owner's tool) leave it, files that came or
    /// changed are loaded (header and trailer checked; a bad file is left alone and not listed).
    pub fn rescan(&self) {
        let mut on_disk: HashMap<[u8; 32], u64> = HashMap::new();
        let mut points: HashMap<[u8; 32], u64> = HashMap::new();
        let mut talk: Vec<[u8; 32]> = Vec::new();
        let mut spiker: Vec<[u8; 32]> = Vec::new(); // 3.7 Z-SUNUCU
        if let Ok(rd) = fs::read_dir(&self.cfg.dir) {
            for e in rd.flatten() {
                let name = e.file_name();
                let name = name.to_string_lossy();
                if let Some(id) = name.strip_suffix(crate::replay_points::SUFFIX).and_then(id_of) {
                    points.insert(id, e.metadata().map_or(0, |m| m.len()));
                    continue;
                }
                if let Some(id) = name.strip_suffix(crate::replay_talk::SUFFIX).and_then(id_of) {
                    talk.push(id); // 3.6 G-ONE-CIKAN
                    continue;
                }
                if let Some(id) = name.strip_suffix(SPIKER_SUFFIX).and_then(id_of) {
                    spiker.push(id); // 3.7 Z-SUNUCU
                    continue;
                }
                let Some(stem) = name.strip_suffix(SUFFIX) else { continue };
                let Some(id) = id_of(stem) else { continue };
                let Ok(md) = e.metadata() else { continue };
                if md.is_file() {
                    on_disk.insert(id, md.len());
                }
            }
        }
        let known: Vec<([u8; 32], u64, Option<u64>)> = {
            let ix = self.index.lock().unwrap();
            ix.by_id.values().map(|e| (e.id, e.bytes, e.points.map(|p| p.0))).collect()
        };
        for (id, bytes, pts) in &known {
            if on_disk.get(id) != Some(bytes) {
                if self.index.lock().unwrap().remove(id).is_some() && !on_disk.contains_key(id) {
                    inc(&self.counters.removed_outside);
                }
            } else if points.get(id).copied() != *pts {
                // G-SUNUCU-NOKTA: its `.b5p` came, went or changed: the entry is loaded again with it
                self.index.lock().unwrap().remove(id);
            }
        }
        // 3.6 DURUM-TEKRAR: a `.b5p` whose `.b5r` went (the owner's tool) goes too
        for id in points.keys() {
            if !on_disk.contains_key(id) {
                let _ = fs::remove_file(self.points_path(id));
            }
        }
        // 3.6 G-ONE-CIKAN: a `.b5t` whose `.b5r` went goes too
        for id in &talk {
            if !on_disk.contains_key(id) {
                let _ = fs::remove_file(self.talk_path(id));
            }
        }
        // 3.7 Z-SUNUCU: the commentator's lines whose `.b5r` went go too (a `.b5r` written since the folder was read keeps its own)
        // The folder was read a moment ago: each id, from there or already counted, is looked at again under the lock.
        let counted: Vec<[u8; 32]> = self.spiker_lock().iter().copied().collect();
        for id in spiker.iter().chain(&counted) {
            let mut lines = self.spiker_lock();
            if !self.spiker_path(id).exists() {
                lines.remove(id);
            } else if on_disk.contains_key(id) || self.path_of(id).exists() {
                lines.insert(*id);
            } else if fs::remove_file(self.spiker_path(id)).is_ok() {
                lines.remove(id);
            }
        }
        for (id, len) in on_disk {
            if self.index.lock().unwrap().by_id.get(&id).map(|e| e.bytes) == Some(len) {
                continue;
            }
            match load_entry(&self.path_of(&id), &id) {
                Ok(mut e) => {
                    inc(&self.counters.loaded);
                    e.points = load_points(&self.points_path(&id), &id, &self.counters.points_bad_files);
                    self.index.lock().unwrap().insert(e);
                }
                Err(_) => inc(&self.counters.bad_files),
            }
        }
    }

    fn delete(&self, id: &[u8; 32]) -> bool {
        let ok = match fs::remove_file(self.path_of(id)) {
            Ok(()) => true,
            Err(e) => e.kind() == io::ErrorKind::NotFound,
        };
        if ok {
            let _ = fs::remove_file(self.points_path(id)); // 3.6 DURUM-TEKRAR: its round points go with it
            let _ = fs::remove_file(self.talk_path(id)); // 3.6 G-ONE-CIKAN: its voice markers too
            self.remove_spiker(id); // 3.7 Z-SUNUCU: and the commentator's lines
            self.index.lock().unwrap().remove(id);
        }
        ok
    }

    /// Age, then the caps: the oldest files go first.
    pub fn sweep(&self, now_unix: u64) {
        let max_age = self.cfg.max_age_days.saturating_mul(86_400);
        loop {
            let victim = {
                let ix = self.index.lock().unwrap();
                match ix.order.iter().next() {
                    Some((created, id)) if created.saturating_add(max_age) < now_unix => Some((*id, true)),
                    Some((_, id)) if ix.total > self.cfg.max_bytes || ix.by_id.len() > self.cfg.max_files => Some((*id, false)),
                    _ => None,
                }
            };
            let Some((id, age)) = victim else { break };
            if !self.delete(&id) {
                // a file that cannot be deleted leaves the index anyway (it is no longer listed)
                self.index.lock().unwrap().remove(&id);
            }
            inc(if age { &self.counters.evicted_age } else { &self.counters.evicted_cap });
        }
    }

    /// Make room for `bytes` more (and one more file), oldest first, never `keep`. False if even an empty store
    /// cannot hold it.
    fn make_room(&self, bytes: u64, keep: &[u8; 32]) -> bool {
        if bytes > self.cfg.max_bytes || self.cfg.max_files == 0 {
            return false;
        }
        loop {
            let victim = {
                let ix = self.index.lock().unwrap();
                let held = ix.by_id.get(keep).map_or(0, |e| e.disk_bytes());
                let others = ix.by_id.len() - ix.by_id.contains_key(keep) as usize;
                let total = ix.total - held;
                if total + bytes <= self.cfg.max_bytes && others < self.cfg.max_files {
                    return true;
                }
                ix.order.iter().map(|x| x.1).find(|id| id != keep)
            };
            let Some(id) = victim else { return false };
            if !self.delete(&id) {
                self.index.lock().unwrap().remove(&id);
            }
            inc(&self.counters.evicted_cap);
        }
    }

    /// Write the file to `tmp/`, sync it, rename it into place, sync the folder. Returns the trailer's SHA-256.
    fn write_atomic(&self, cap: &Capture, p: &Prepared) -> io::Result<[u8; 32]> {
        let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
        let tmp = self.cfg.dir.join("tmp").join(format!("{}.{}.{}.part", crate::util::hex(&p.id[..8]), std::process::id(), seq));
        let res = (|| {
            let mut o = fs::OpenOptions::new();
            o.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                o.mode(0o600);
            }
            let f = o.open(&tmp)?;
            let mut w = io::BufWriter::with_capacity(64 << 10, f);
            let sha = write_records(cap, p, &mut w)?;
            let f = w.into_inner().map_err(|e| e.into_error())?;
            if f.metadata()?.len() != p.size {
                return Err(io::Error::other("size"));
            }
            f.sync_all()?;
            drop(f);
            fs::rename(&tmp, self.path_of(&p.id))?;
            #[cfg(unix)]
            fs::File::open(&self.cfg.dir)?.sync_all()?;
            Ok(sha)
        })();
        if res.is_err() {
            let _ = fs::remove_file(&tmp);
        }
        res
    }

    fn points_path(&self, id: &[u8; 32]) -> PathBuf {
        self.cfg.dir.join(format!("{}{}", crate::util::hex(id), crate::replay_points::SUFFIX))
    }

    fn talk_path(&self, id: &[u8; 32]) -> PathBuf {
        self.cfg.dir.join(format!("{}{}", crate::util::hex(id), crate::replay_talk::SUFFIX))
    }

    fn spiker_path(&self, id: &[u8; 32]) -> PathBuf {
        self.cfg.dir.join(format!("{}{}", crate::util::hex(id), SPIKER_SUFFIX))
    }

    fn spiker_lock(&self) -> std::sync::MutexGuard<'_, HashSet<[u8; 32]>> {
        self.spiker.lock().unwrap_or_else(|e| e.into_inner())
    }

    /// The line file goes and is uncounted in one step (a file that cannot be removed stays counted).
    fn remove_spiker(&self, id: &[u8; 32]) {
        let mut lines = self.spiker_lock();
        match fs::remove_file(self.spiker_path(id)) {
            Err(e) if e.kind() != io::ErrorKind::NotFound => {}
            _ => {
                lines.remove(id);
            }
        }
    }

    /// 3.7 Z-SUNUCU: how many stored matches have the commentator's lines.
    pub fn spiker_files(&self) -> usize {
        self.spiker_lock().len()
    }

    /// 3.7 Z-SUNUCU: the header of a stored match, read from its file (None: not stored, or the owner's tool has just removed it).
    pub fn header(&self, id: &[u8; 32]) -> Option<ReplayHeader> {
        self.entry(id)?;
        read_header(&self.path_of(id)).ok().filter(|h| h.match_id == crate::util::hex(id))
    }

    /// 3.7 Z-SUNUCU: the line file of a match as it is (None: none; a file above the cap reads as empty, which no reader takes).
    pub fn read_spiker(&self, id: &[u8; 32]) -> Option<Vec<u8>> {
        let f = fs::File::open(self.spiker_path(id)).ok()?;
        let mut b = Vec::new();
        f.take(crate::spiker::FILE_MAX + 1).read_to_end(&mut b).ok()?;
        Some(if b.len() as u64 > crate::spiker::FILE_MAX { Vec::new() } else { b })
    }

    /// 3.7 Z-SUNUCU: the lines beside their match: `tmp/`, synced, renamed, the folder synced (a crash leaves none or all). False,
    /// and nothing written, when the match is gone, is no longer the file the lines were asked for (`upload`), or has lines.
    pub fn write_spiker(&self, id: &[u8; 32], upload: bool, b: &[u8]) -> io::Result<bool> {
        let _gate = self.gate.lock().unwrap_or_else(|e| e.into_inner()); // no recording replaces the file meanwhile
        let same = |s: &Self| s.entry(id).is_some_and(|e| e.upload == upload) && s.path_of(id).exists();
        if !same(self) || self.spiker_path(id).exists() {
            return Ok(false);
        }
        let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
        let tmp = self.cfg.dir.join("tmp").join(format!("{}.{}.{}.y.part", crate::util::hex(&id[..8]), std::process::id(), seq));
        let res = (|| {
            let mut o = fs::OpenOptions::new();
            o.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                o.mode(0o600);
            }
            let mut f = o.open(&tmp)?;
            f.write_all(b)?;
            f.sync_all()?;
            drop(f);
            // Looked at again, renamed and counted in one step. An eviction removes the `.b5r` first and takes this lock for the
            // lines afterwards: either it is seen here, or it removes what is renamed here.
            let mut lines = self.spiker_lock();
            if !same(self) {
                return Ok(false);
            }
            fs::rename(&tmp, self.spiker_path(id))?;
            lines.insert(*id);
            drop(lines);
            #[cfg(unix)]
            fs::File::open(&self.cfg.dir)?.sync_all()?;
            Ok(true)
        })();
        if !matches!(res, Ok(true)) {
            let _ = fs::remove_file(&tmp);
        }
        res
    }

    /// 3.6 G-ONE-CIKAN: the voice markers beside the `.b5r` just written (`<id>.b5t`: tmp, sync, rename). A failure
    /// leaves no `.b5t` (the `.b5r` is untouched); a longer recording of the same match without markers keeps the
    /// earlier one. At most ~80 KiB (`replay_talk::ENTRIES_MAX`), outside `max_bytes` (the `.b5r` it sits by is MBs).
    pub fn talk_markers(&self, id: &[u8; 32]) -> Option<(u32, Vec<(u32, u8)>)> {
        crate::replay_talk::parse(&fs::read(self.talk_path(id)).ok()?, id)
    }

    fn write_talk(&self, id: &[u8; 32], ds_epoch: u32, talk: &[(u32, u8)]) {
        let Some(b) = crate::replay_talk::encode(id, ds_epoch, talk) else { return };
        let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
        let tmp = self.cfg.dir.join("tmp").join(format!("{}.{}.{}.t.part", crate::util::hex(&id[..8]), std::process::id(), seq));
        let res = (|| {
            let mut o = fs::OpenOptions::new();
            o.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                o.mode(0o600);
            }
            let mut f = o.open(&tmp)?;
            f.write_all(&b)?;
            f.sync_all()?;
            drop(f);
            fs::rename(&tmp, self.talk_path(id))
        })();
        if res.is_err() {
            let _ = fs::remove_file(&tmp);
        }
    }

    /// G-SUNUCU-NOKTA: one point of `room`'s recorded session, appended to the room's stream at once (a stream of
    /// another session is dropped first: its session was never captured).
    pub fn point(&self, room: u32, p: &crate::replay_points::PointBox) {
        let mut st = self.streams.lock().unwrap();
        if st.get(&room).is_some_and(|(s, _)| s.ds_epoch() != p.ds_epoch) {
            if let Some((s, _)) = st.remove(&room) {
                s.abort();
                inc(&self.counters.streams_aborted);
            }
        }
        if !st.contains_key(&room) {
            let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
            let tmp = self.cfg.dir.join("tmp").join(format!("room{}.{}.{}.{}.s.part", room, p.ds_epoch, std::process::id(), seq));
            match crate::replay_points::Stream::create(tmp, p.ds_epoch) {
                Ok(s) => {
                    st.insert(room, (s, std::time::Instant::now()));
                }
                Err(_) => {
                    inc(&self.counters.points_errors);
                    return;
                }
            }
        }
        let Some((s, at)) = st.get_mut(&room) else { return };
        *at = std::time::Instant::now();
        match s.append(p) {
            Ok(()) => inc(&self.counters.points_streamed),
            Err(crate::replay_points::Skip::Io) => inc(&self.counters.points_errors),
            Err(_) => inc(&self.counters.points_dropped),
        }
    }

    /// G-SUNUCU-NOKTA: drop `room`'s stream (its session will not be captured).
    pub fn point_abort(&self, room: u32) {
        if let Some((s, _)) = self.streams.lock().unwrap().remove(&room) {
            s.abort();
            inc(&self.counters.streams_aborted);
        }
    }

    /// G-SUNUCU-NOKTA: the streams being written now: (rooms, bytes on disk).
    pub fn streams_usage(&self) -> (usize, u64) {
        let st = self.streams.lock().unwrap();
        (st.len(), st.values().map(|(s, _)| s.bytes()).sum())
    }

    /// Streams with no point for [`STREAM_IDLE_SECS`] (their end was lost) are dropped.
    fn streams_sweep(&self) {
        let mut st = self.streams.lock().unwrap();
        let old: Vec<u32> = st.iter().filter(|(_, (_, at))| at.elapsed() >= Duration::from_secs(STREAM_IDLE_SECS)).map(|(r, _)| *r).collect();
        for r in old {
            if let Some((s, _)) = st.remove(&r) {
                s.abort();
                inc(&self.counters.streams_aborted);
            }
        }
    }

    /// The capture's point stream, if it names one of its session.
    fn take_stream(&self, cap: &Capture) -> Option<crate::replay_points::Stream> {
        let room = cap.points_room?;
        let (s, _) = self.streams.lock().unwrap().remove(&room)?;
        if s.ds_epoch() == cap.open.ds_epoch && s.count() > 0 {
            Some(s)
        } else {
            s.abort();
            inc(&self.counters.streams_aborted);
            None
        }
    }

    /// The stream finished beside the `.b5r` just written (`<id>.b5p`, renamed into place, the folder synced). None
    /// when it failed (no `.b5p`; the `.b5r` is untouched).
    fn finish_points(&self, s: crate::replay_points::Stream, id: &[u8; 32]) -> Option<(u64, [u8; 32])> {
        match s.finish(id, &self.points_path(id)) {
            Ok(r) => {
                #[cfg(unix)]
                let _ = fs::File::open(&self.cfg.dir).and_then(|d| d.sync_all());
                inc(&self.counters.points_written);
                Some(r)
            }
            Err(_) => {
                inc(&self.counters.points_errors);
                None
            }
        }
    }

    /// 3.6 DURUM-TEKRAR: the round points of a stored match, checked ([`crate::replay_points::parse`]); None without a
    /// `.b5p` or with a bad one. For the replay player's jumps (job 5) and the tools.
    pub fn read_points(&self, id: &[u8; 32]) -> Option<(Vec<u8>, crate::replay_points::Points)> {
        let b = fs::read(self.points_path(id)).ok()?;
        let p = crate::replay_points::parse(&b).ok()?;
        (p.match_id == Some(*id)).then_some((b, p))
    }

    /// The writer thread's work for one capture (also called directly by tests). Memory: the capture it is given, one
    /// record at a time and a 64 KiB write buffer; never a copy of the file.
    pub fn ingest(&self, cap: &Capture, now_unix: u64) -> Outcome {
        // G-SUNUCU-NOKTA: the session's point stream (dropped on every path that stores no `.b5r`)
        let stream = self.take_stream(cap);
        let out = self.ingest_with(cap, now_unix, stream, None, None).0;
        out
    }

    /// 3.7 P-YEREL (§B.9): an uploaded match (its file already passed [`parse_file`] and became `cap` through
    /// [`capture_of_upload`]): stored like a capture with `src` / `by` in its header, but it never replaces or extends a
    /// stored match (`Exists`; the server's own capture, in turn, always replaces an uploaded one: review round 1), and the
    /// uploads together stay within `up_max_bytes` / `up_max_files` (their own oldest go
    /// first; then the store's usual caps).
    pub fn ingest_upload(&self, cap: &Capture, meta: &UploadMeta, now_unix: u64, up_max_bytes: u64, up_max_files: usize) -> Outcome {
        self.ingest_with(cap, now_unix, None, Some((meta, up_max_bytes, up_max_files)), None).0
    }

    /// 3.7 Y-LANESIT (YUKLENEN-TEKRAR-NOKTA): [`Store::ingest_upload`] with the upload's round points (`points`, a whole
    /// `.b5p` as the LAN server wrote it). They are kept beside the file only when the file is newly stored, they parse
    /// strictly ([`crate::replay_points::parse`]), their trailer names the id computed here, every point is of the file's
    /// session, and both fit the caps; otherwise the file is stored alone. Returns the outcome and whether points were kept.
    pub fn ingest_upload_points(
        &self,
        cap: &Capture,
        meta: &UploadMeta,
        now_unix: u64,
        up_max_bytes: u64,
        up_max_files: usize,
        points: Option<&[u8]>,
    ) -> (Outcome, bool) {
        self.ingest_with(cap, now_unix, None, Some((meta, up_max_bytes, up_max_files)), points)
    }

    /// 3.7 Y-LANESIT: an uploaded `.b5p` for the match `id` of session `ds_epoch` (see [`Store::ingest_upload_points`]).
    fn upload_points_ok(b: &[u8], id: &[u8; 32], ds_epoch: u32) -> bool {
        match crate::replay_points::parse(b) {
            Ok(p) => p.match_id.as_ref() == Some(id) && p.entries.iter().all(|e| e.ds_epoch == ds_epoch),
            Err(_) => false,
        }
    }

    /// 3.7 Y-LANESIT: write an uploaded (checked) `.b5p` beside its file: `tmp/`, synced, renamed. (bytes, its trailer's hash).
    fn write_points_bytes(&self, id: &[u8; 32], b: &[u8]) -> Option<(u64, [u8; 32])> {
        let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
        let tmp = self.cfg.dir.join("tmp").join(format!("{}.{}.{}.u.part", crate::util::hex(&id[..8]), std::process::id(), seq));
        let res = (|| {
            let mut o = fs::OpenOptions::new();
            o.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                o.mode(0o600);
            }
            let mut f = o.open(&tmp)?;
            f.write_all(b)?;
            f.sync_all()?;
            drop(f);
            fs::rename(&tmp, self.points_path(id))
        })();
        if res.is_err() {
            let _ = fs::remove_file(&tmp);
            inc(&self.counters.points_errors);
            return None;
        }
        inc(&self.counters.points_written);
        let mut h = [0u8; 32];
        h.copy_from_slice(&b[b.len() - 32..]);
        Some((b.len() as u64, h))
    }

    /// (files, bytes) of the uploaded matches.
    pub fn upload_usage(&self) -> (usize, u64) {
        let ix = self.index.lock().unwrap();
        (ix.up_count, ix.up_total)
    }

    /// 3.7 P-YEREL: room for one more uploaded file of `bytes`: the oldest UPLOADED files go until the uploads fit their share.
    /// False when the file alone is above the share.
    fn make_room_uploads(&self, bytes: u64, max_bytes: u64, max_files: usize) -> bool {
        if bytes > max_bytes || max_files == 0 {
            return false;
        }
        loop {
            let victim = {
                let ix = self.index.lock().unwrap();
                if ix.up_total + bytes <= max_bytes && ix.up_count < max_files {
                    return true;
                }
                ix.order.iter().map(|x| x.1).find(|id| ix.by_id.get(id).is_some_and(|e| e.upload))
            };
            let Some(id) = victim else { return false };
            if !self.delete(&id) {
                self.index.lock().unwrap().remove(&id);
            }
            inc(&self.counters.evicted_cap);
        }
    }

    fn ingest_with(
        &self,
        cap: &Capture,
        now_unix: u64,
        stream: Option<crate::replay_points::Stream>,
        up: Option<(&UploadMeta, u64, usize)>,
        up_points: Option<&[u8]>,
    ) -> (Outcome, bool) {
        let mut kept = false;
        let o = self.ingest_inner(cap, now_unix, stream, up, up_points, &mut kept);
        (o, kept)
    }

    fn ingest_inner(
        &self,
        cap: &Capture,
        now_unix: u64,
        stream: Option<crate::replay_points::Stream>,
        up: Option<(&UploadMeta, u64, usize)>,
        up_points: Option<&[u8]>,
        kept: &mut bool,
    ) -> Outcome {
        let _gate = self.gate.lock().unwrap_or_else(|e| e.into_inner());
        let drop_stream = |s: Option<crate::replay_points::Stream>| {
            if let Some(s) = s {
                s.abort();
                inc(&self.counters.streams_aborted);
            }
        };
        let p = match prepare_with(cap, now_unix, up.map(|u| u.0)) {
            Ok(p) => p,
            Err(r) => {
                drop_stream(stream);
                inc(match r {
                    Refuse::NoSetup => &self.counters.refused_no_setup,
                    Refuse::TooShort(_) => &self.counters.refused_short,
                    Refuse::TooLarge(_) => &self.counters.refused_large,
                    Refuse::Bad(_) => &self.counters.refused_bad,
                });
                return Outcome::Refused(r);
            }
        };
        let id = p.id;
        if p.size > self.cfg.file_max {
            drop_stream(stream);
            inc(&self.counters.refused_large);
            return Outcome::Refused(Refuse::TooLarge(p.size));
        }
        // the same match once: a longer recording with the same overlap replaces it, anything else is dropped
        let mut extended = false;
        let mut old_entry = self.entry(&id);
        if up.is_none() && old_entry.as_ref().is_some_and(|e| e.upload) {
            // 3.7 P-YEREL (review round 1): the server's own capture always takes the place of an UPLOADED file with
            // the same id, whatever its set count or prefix (a spectator knows the id inputs and could upload a
            // forged, longer match before the room closes)
            if !self.delete(&id) {
                drop_stream(stream);
                inc(&self.counters.write_errors);
                return Outcome::WriteError("cannot remove the uploaded file".into());
            }
            old_entry = None;
        }
        if let Some(old) = old_entry {
            // 3.7 P-YEREL: an upload never replaces a stored match (nobody may rewrite what others download)
            if old.sets >= p.walk.sets || up.is_some() {
                drop_stream(stream);
                inc(&self.counters.exists);
                return Outcome::Exists(id);
            }
            let mut w = SetWalk::new(&cap.open, Some(old.sets));
            for r in &cap.records {
                if let SpectRecord::Sets(s) = r {
                    if w.push(s).is_err() {
                        break;
                    }
                }
            }
            let same = w.finish().prefix == Some(old.sets_sha256);
            if !same {
                drop_stream(stream);
                inc(&self.counters.conflict);
                return Outcome::Conflict(id);
            }
            extended = true;
        }
        // the room for the `.b5r` and its points together (H-322: the points count in max_bytes); without room for
        // both, the `.b5r` alone as before
        let pts_size = stream.as_ref().map_or(0, |s| s.bytes() + crate::replay_points::TRAILER as u64);
        let stream = if stream.is_some() && !self.make_room(p.size + pts_size, &id) {
            drop_stream(stream);
            None
        } else {
            stream
        };
        // 3.7 Y-LANESIT: an upload's round points, checked against the id computed here; kept only with room for both
        let mut up_pts = up_points.filter(|b| Self::upload_points_ok(b, &id, cap.open.ds_epoch));
        if up_points.is_some() && up_pts.is_none() {
            inc(&self.counters.points_bad_files);
        }
        if let Some((_, ub, uf)) = up {
            if up_pts.is_some_and(|b| !self.make_room_uploads(p.size + b.len() as u64, ub, uf)) {
                up_pts = None;
                inc(&self.counters.points_dropped);
            }
            if !self.make_room_uploads(p.size, ub, uf) {
                inc(&self.counters.refused_large);
                return Outcome::Refused(Refuse::TooLarge(p.size));
            }
        }
        if up_pts.is_some_and(|b| !self.make_room(p.size + b.len() as u64, &id)) {
            up_pts = None;
            inc(&self.counters.points_dropped);
        }
        if !self.make_room(p.size, &id) {
            drop_stream(stream);
            inc(&self.counters.refused_large);
            return Outcome::Refused(Refuse::TooLarge(p.size));
        }
        let sha = match self.write_atomic(cap, &p) {
            Ok(s) => s,
            Err(e) => {
                drop_stream(stream);
                inc(&self.counters.write_errors);
                return Outcome::WriteError(e.to_string());
            }
        };
        // the points after the `.b5r` (a crash between the two leaves the `.b5r` alone); a longer recording of the
        // same match without points keeps the earlier `.b5p` (its points lie on the common sets)
        let old_points = self.entry(&id).and_then(|e| e.points);
        let points = match (stream, up_pts) {
            (Some(s), _) => {
                let _ = fs::remove_file(self.points_path(&id));
                self.finish_points(s, &id)
            }
            // 3.7 Y-LANESIT: an upload is never stored over an existing match, so there are no old points to keep
            (None, Some(b)) => {
                let _ = fs::remove_file(self.points_path(&id));
                let w = self.write_points_bytes(&id, b);
                *kept = w.is_some();
                w
            }
            (None, None) => old_points,
        };
        if !cap.talk.is_empty() {
            self.write_talk(&id, cap.open.ds_epoch, &cap.talk); // 3.6 G-ONE-CIKAN
        }
        let h = p.header;
        self.index.lock().unwrap().insert(Entry {
            id,
            created_unix: h.created_unix,
            bytes: p.size,
            sets: h.sets,
            sets_sha256: hex32(&h.sets_sha256),
            sha256: sha,
            points,
            upload: !h.src.is_empty(),
        });
        if extended {
            inc(&self.counters.extended);
            Outcome::Extended(id)
        } else {
            inc(&self.counters.stored);
            Outcome::Stored(id)
        }
    }

    /// A list page, newest first: (items, more, total). The ids are taken under the index lock, the items are read
    /// from the files' header lines after it (a file deleted meanwhile is left out of the page).
    pub fn list(&self, page: u32) -> (Vec<ReplayItem>, bool, u32) {
        inc(&self.counters.lists);
        let (page_entries, total) = {
            let ix = self.index.lock().unwrap();
            let skip = (page as usize).saturating_mul(PAGE_ITEMS);
            let v: Vec<Entry> =
                ix.order.iter().rev().skip(skip).take(PAGE_ITEMS).filter_map(|(_, id)| ix.by_id.get(id)).cloned().collect();
            (v, ix.by_id.len())
        };
        let skip = (page as usize).saturating_mul(PAGE_ITEMS);
        let more = skip.saturating_add(page_entries.len()) < total;
        let items = page_entries
            .iter()
            .filter_map(|e| {
                let h = read_header(&self.path_of(&e.id)).ok()?;
                (h.match_id == crate::util::hex(&e.id)).then(|| ReplayItem {
                    id: h.match_id,
                    created_unix: e.created_unix,
                    duration_ms: duration_ms(e.sets),
                    sets: e.sets,
                    players: h.players,
                    bytes: e.bytes,
                    watch: h.watch,
                    engine: h.engine,
                    sim: (h.key == KEY_SIM8).then(|| h.sim.clone()), // REPLAY-SIMID
                    points: e.points.map(|p| p.0),                     // G-SUNUCU-NOKTA
                    talk: self.talk_size(&e.id),                       // G-ONE-CIKAN-2
                    src: (!h.src.is_empty()).then(|| h.src.clone()),   // 3.7 P-YEREL
                    by: (!h.src.is_empty() && !h.by.is_empty()).then(|| h.by.clone()),
                })
            })
            .collect();
        (items, more, total.min(u32::MAX as usize) as u32)
    }

    fn dl_take(&self, n: usize) -> bool {
        let now = self.clock.now_us();
        let mut b = self.dl.lock().unwrap();
        if b.1 == 0 {
            b.0 = self.cfg.dl_burst;
        } else {
            let dt = now.saturating_sub(b.1) as f64 / 1e6;
            b.0 = (b.0 + dt * self.cfg.dl_per_s).min(self.cfg.dl_burst);
        }
        b.1 = now.max(1);
        if b.0 >= n as f64 {
            b.0 -= n as f64;
            true
        } else {
            false
        }
    }

    /// Up to [`PART_MAX`] bytes of a stored file from `offset`. `id` is client text: only a valid id that is a key of
    /// the index opens anything, and the path is built from that key.
    pub fn read_part(&self, id: &str, offset: u64) -> Result<Part, PartError> {
        self.read_part_of(id, offset, false)
    }

    /// [`Store::read_part`] of the file itself, or (`points`) of its round points (`<id>.b5p`; NotFound without one).
    pub fn read_part_of(&self, id: &str, offset: u64, points: bool) -> Result<Part, PartError> {
        let Some(key) = id_of(id) else {
            inc(&self.counters.bad_requests);
            return Err(PartError::Bad);
        };
        let Some(e) = self.entry(&key) else {
            inc(&self.counters.not_found);
            return Err(PartError::NotFound);
        };
        // G-SUNUCU-NOKTA: the `.b5p` has its own length and hash (its trailer's)
        let (bytes, file_sha, path) = if points {
            let Some((b, h)) = e.points else {
                inc(&self.counters.not_found);
                return Err(PartError::NotFound);
            };
            (b, h, self.points_path(&key))
        } else {
            (e.bytes, e.sha256, self.path_of(&key))
        };
        if offset >= bytes {
            inc(&self.counters.bad_requests);
            return Err(PartError::Bad);
        }
        let len = (bytes - offset).min(PART_MAX as u64) as usize;
        if !self.dl_take(len) {
            inc(&self.counters.busy);
            return Err(PartError::Busy);
        }
        let mut data = vec![0u8; len];
        let ok = (|| -> io::Result<()> {
            let mut f = fs::File::open(&path)?;
            if f.metadata()?.len() != bytes {
                return Err(io::Error::other("changed"));
            }
            f.seek(SeekFrom::Start(offset))?;
            f.read_exact(&mut data)
        })();
        if ok.is_err() {
            // gone (the owner's tool, the sweep) or replaced: the next rescan fixes the index
            inc(&self.counters.not_found);
            return Err(PartError::NotFound);
        }
        inc(&self.counters.parts);
        self.counters.part_bytes.fetch_add(len as u64, Ordering::Relaxed);
        Ok(Part { id: crate::util::hex(&key), offset, total: bytes, sha256: crate::util::hex(&file_sha), data })
    }

    /// 3.6 G-ONE-CIKAN-2: the size of `<id>.b5t` when its length is one [`crate::replay_talk`] can have (the content is
    /// checked when it is served); None = no markers. One stat per listed item.
    fn talk_size(&self, id: &[u8; 32]) -> Option<u64> {
        use crate::replay_talk::{ENTRIES_MAX, ENTRY, HEAD, TAIL};
        let n = fs::metadata(self.talk_path(id)).ok().filter(|m| m.is_file())?.len();
        let fixed = (HEAD + TAIL) as u64;
        (n > fixed && n <= fixed + (ENTRY * ENTRIES_MAX) as u64 && (n - fixed) % ENTRY as u64 == 0).then_some(n)
    }

    /// 3.6 G-ONE-CIKAN-2: a part of the match's voice activity markers (`<id>.b5t`): checked whole first (the strict
    /// [`crate::replay_talk::parse`]: the id, the count, the order, the hash), `total` = its length, `sha256` = its trailer
    /// (the hash of every byte before it). The download budget applies as for the replay. No markers = REPLAY_NOT_FOUND.
    pub fn read_talk_part(&self, id: &str, offset: u64) -> Result<Part, PartError> {
        let Some(key) = id_of(id) else {
            inc(&self.counters.bad_requests);
            return Err(PartError::Bad);
        };
        if self.entry(&key).is_none() {
            inc(&self.counters.not_found);
            return Err(PartError::NotFound);
        }
        let Some(total) = self.talk_size(&key) else {
            inc(&self.counters.not_found);
            return Err(PartError::NotFound);
        };
        if offset >= total {
            inc(&self.counters.bad_requests);
            return Err(PartError::Bad);
        }
        let b = match fs::read(self.talk_path(&key)) {
            Ok(b) if b.len() as u64 == total && crate::replay_talk::parse(&b, &key).is_some() => b,
            _ => {
                inc(&self.counters.not_found);
                return Err(PartError::NotFound);
            }
        };
        let len = (total - offset).min(PART_MAX as u64) as usize;
        if !self.dl_take(len) {
            inc(&self.counters.busy);
            return Err(PartError::Busy);
        }
        let sha = crate::util::hex(&b[b.len() - crate::replay_talk::TAIL..]);
        let data = b[offset as usize..offset as usize + len].to_vec();
        inc(&self.counters.parts);
        self.counters.part_bytes.fetch_add(len as u64, Ordering::Relaxed);
        Ok(Part { id: crate::util::hex(&key), offset, total, sha256: sha, data })
    }

    pub fn counters_line(&self) -> String {
        let c = &self.counters;
        let g = |x: &AtomicU64| x.load(Ordering::Relaxed);
        let (n, b) = self.usage();
        format!(
            "files={} bytes={} stored={} extended={} exists={} conflict={} refused(short={} no_setup={} bad={} large={}) \
             write_errors={} evicted(age={} cap={}) removed_outside={} bad_files={} lists={} parts={} busy={} \
             points(files={} streamed={} dropped={} errors={} aborted={} bad={})",
            n,
            b,
            g(&c.stored),
            g(&c.extended),
            g(&c.exists),
            g(&c.conflict),
            g(&c.refused_short),
            g(&c.refused_no_setup),
            g(&c.refused_bad),
            g(&c.refused_large),
            g(&c.write_errors),
            g(&c.evicted_age),
            g(&c.evicted_cap),
            g(&c.removed_outside),
            g(&c.bad_files),
            g(&c.lists),
            g(&c.parts),
            g(&c.busy),
            g(&c.points_written),
            g(&c.points_streamed),
            g(&c.points_dropped),
            g(&c.points_errors),
            g(&c.streams_aborted),
            g(&c.points_bad_files)
        )
    }
}

// ------------------------------------------------------------------ relay -> writer

/// The relay loop's end of the writer queue: bounded in bytes and in items; never blocks.
#[derive(Clone)]
pub struct ReplaySink {
    tx: mpsc::SyncSender<Capture>,
    /// G-SUNUCU-NOKTA: the round points (a second queue: the writer drains it before every capture)
    ptx: mpsc::SyncSender<PointMsg>,
    queued: Arc<AtomicUsize>,
    pub offered: Arc<AtomicU64>,
    pub dropped: Arc<AtomicU64>,
}

impl ReplaySink {
    /// Hand a capture to the writer, or drop it (queue full). Returns whether it was queued.
    pub fn offer(&self, cap: Capture) -> bool {
        self.offered.fetch_add(1, Ordering::Relaxed);
        let n = cap.bytes.max(1);
        if self.queued.fetch_add(n, Ordering::AcqRel) + n > QUEUE_BYTES_MAX {
            self.queued.fetch_sub(n, Ordering::AcqRel);
            self.dropped.fetch_add(1, Ordering::Relaxed);
            return false;
        }
        if self.tx.try_send(cap).is_err() {
            self.queued.fetch_sub(n, Ordering::AcqRel);
            self.dropped.fetch_add(1, Ordering::Relaxed);
            return false;
        }
        true
    }

    /// G-SUNUCU-NOKTA: hand a point (or a stream's end) to the writer, or drop it (queue full; counted with the
    /// captures' bytes). Returns whether it was queued; a lost point makes the relay start over with a full one
    /// (`Relay::replay_point_lost`).
    pub fn offer_point(&self, m: PointMsg) -> bool {
        let n = match &m {
            PointMsg::Point { point, .. } => point.data.len().max(1),
            PointMsg::Abort { .. } => 1,
        };
        if matches!(m, PointMsg::Point { .. }) && self.queued.fetch_add(n, Ordering::AcqRel) + n > QUEUE_BYTES_MAX {
            self.queued.fetch_sub(n, Ordering::AcqRel);
            return false;
        }
        let is_point = matches!(m, PointMsg::Point { .. });
        if self.ptx.try_send(m).is_err() {
            if is_point {
                self.queued.fetch_sub(n, Ordering::AcqRel);
            }
            return false;
        }
        true
    }

    pub fn queued_bytes(&self) -> usize {
        self.queued.load(Ordering::Acquire)
    }

    /// B5-FMT2: the queue's byte counter, shared with the relay (`Relay::replays_share_budget`): the relay counts it with
    /// its own parked captures against [`INFLIGHT_BYTES_MAX`].
    pub fn budget_handle(&self) -> Arc<AtomicUsize> {
        self.queued.clone()
    }
}

/// A sink whose receiver the caller drives (tests of the queue bounds; its points are not received).
pub fn sink_pair() -> (ReplaySink, mpsc::Receiver<Capture>, Arc<AtomicUsize>) {
    let (sink, rx, _prx, queued) = sink_parts();
    (sink, rx, queued)
}

/// A sink and both of its receivers (captures, points).
pub fn sink_parts() -> (ReplaySink, mpsc::Receiver<Capture>, mpsc::Receiver<PointMsg>, Arc<AtomicUsize>) {
    let (tx, rx) = mpsc::sync_channel(QUEUE_ITEMS_MAX);
    let (ptx, prx) = mpsc::sync_channel(POINT_QUEUE_ITEMS);
    let queued = Arc::new(AtomicUsize::new(0));
    (ReplaySink { tx, ptx, queued: queued.clone(), offered: Arc::default(), dropped: Arc::default() }, rx, prx, queued)
}

/// G-SUNUCU-NOKTA: the writer's work for the queued points (all of them: a capture behind them finishes their stream).
pub fn drain_points(store: &Store, prx: &mpsc::Receiver<PointMsg>, queued: &AtomicUsize) {
    while let Ok(m) = prx.try_recv() {
        match m {
            PointMsg::Point { room, point } => {
                store.point(room, &point);
                queued.fetch_sub(point.data.len().max(1), Ordering::AcqRel);
            }
            PointMsg::Abort { room } => store.point_abort(room),
        }
    }
}

/// The `blt2-replays` writer thread: stores what the relay hands over, rescans the folder every minute and sweeps
/// every hour. `log`: one line per stored or refused recording (ids and counts only: no names, no addresses).
pub fn spawn_writer(store: Arc<Store>, log: bool) -> ReplaySink {
    let (sink, rx, prx, queued) = sink_parts();
    let _ = std::thread::Builder::new().name("blt2-replays".into()).spawn(move || {
        let mut last_rescan = std::time::Instant::now();
        let mut last_sweep = std::time::Instant::now();
        loop {
            // G-SUNUCU-NOKTA: the points first (they are written as they come; a capture finishes its room's stream)
            drain_points(&store, &prx, &queued);
            match rx.recv_timeout(Duration::from_millis(200)) {
                Ok(cap) => {
                    drain_points(&store, &prx, &queued);
                    let n = cap.bytes.max(1);
                    let out = store.ingest(&cap, unix_now());
                    queued.fetch_sub(n, Ordering::AcqRel);
                    if log {
                        let what = match &out {
                            Outcome::Stored(id) => format!("stored {}", &crate::util::hex(id)[..16]),
                            Outcome::Extended(id) => format!("extended {}", &crate::util::hex(id)[..16]),
                            Outcome::Exists(id) => format!("exists {}", &crate::util::hex(id)[..16]),
                            Outcome::Conflict(id) => format!("conflict {}", &crate::util::hex(id)[..16]),
                            Outcome::Refused(r) => format!("not stored: {:?}", r),
                            Outcome::WriteError(e) => format!("write error: {}", e),
                        };
                        eprintln!("[replays] {} ({})", what, store.counters_line());
                    }
                }
                Err(mpsc::RecvTimeoutError::Timeout) => {}
                Err(mpsc::RecvTimeoutError::Disconnected) => break,
            }
            if last_rescan.elapsed() >= Duration::from_secs(RESCAN_SECS) {
                last_rescan = std::time::Instant::now();
                store.rescan();
            }
            if last_sweep.elapsed() >= Duration::from_secs(SWEEP_SECS) {
                last_sweep = std::time::Instant::now();
                store.sweep(unix_now());
                store.streams_sweep();
            }
        }
    });
    sink
}

// ------------------------------------------------------------------ blt2-server flags

/// `--replays on|off` (default off), `--replay-dir PATH` (required with on), `--replay-days N` (90),
/// `--replay-max-mb N` (2048), `--replay-max-files N` (10000), `--replay-points on|off` (off; 3.6 DURUM-TEKRAR). On needs `--mode dedicated` with `--spectate on`
/// (the recording is the spectator store's), or (3.7 P-YEREL) `--mode lan` with `--rejoin on`: the caller passes `dedicated` true for
/// both. Exits with usage text on a bad combination.
pub fn flags(args: &crate::util::Args, dedicated: bool, spectate: bool) -> Option<StoreConfig> {
    let on = match args.get("--replays").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--replays on|off, not {v}");
            std::process::exit(2);
        }
    };
    let dir = args.get("--replay-dir");
    let days: u64 = args.parse("--replay-days", MAX_AGE_DAYS_DEFAULT);
    let mb: u64 = args.parse("--replay-max-mb", MAX_BYTES_DEFAULT >> 20);
    let files: usize = args.parse("--replay-max-files", MAX_FILES_DEFAULT);
    // 3.6 DURUM-TEKRAR (IZLE/FMT2-2): the round points beside the files (`<id>.b5p`); off by default
    let points = match args.get("--replay-points").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--replay-points on|off, not {v}");
            std::process::exit(2);
        }
    };
    if !on {
        if points {
            eprintln!("--replay-points on needs --replays on");
            std::process::exit(2);
        }
        return None;
    }
    if !dedicated || !spectate {
        eprintln!("--replays on needs --mode dedicated and --spectate on, or --mode lan and --rejoin on (B5-1: the server records from the spectator store)");
        std::process::exit(2);
    }
    let Some(dir) = dir.filter(|d| !d.is_empty()) else {
        eprintln!("--replays on needs --replay-dir PATH");
        std::process::exit(2);
    };
    if days == 0 || mb == 0 || files == 0 {
        eprintln!("--replay-days, --replay-max-mb and --replay-max-files must be at least 1");
        std::process::exit(2);
    }
    let mut c = StoreConfig::new(PathBuf::from(dir));
    c.max_age_days = days.min(36_500);
    c.max_bytes = mb.min(1 << 20) << 20;
    c.max_files = files.min(1_000_000);
    c.points = points;
    Some(c)
}
