//! 3.6 DURUM-TEKRAR (IZLE/FMT2-2) and G-SUNUCU-NOKTA (ruling 291, `docs/v36/G-SUNUCU-NOKTA.md`): the server replay's round
//! points, a sidecar file `<match_id>.b5p` next to the match's `.b5r`.
//!
//! A point is a round-start state container exactly as the match parent uploaded it on SPEC_SEED ("B2DZ" v1,
//! `crate::seed_wire`): a full R (the newcomer's base, kept as a point when the chain needs a full one) or the host's
//! replay point (`seed_wire::point::P`: the same round start as a delta against the previous round start). The relay
//! picks which (`relay_b5`: a full point first and at least every [`FULL_EVERY`] points, the deltas between) and hands
//! every point to the replay writer as it arrives; the writer appends it to the room's stream file on disk ([`Stream`]).
//! Nothing of a match's points is held in memory beyond the one being written. At the session's capture the stream gets
//! its trailer (the match id and the hash) and is renamed beside the `.b5r`. The `.b5r` itself is never touched: with
//! the switch off, or with no point, no `.b5p` is written and the `.b5r` is byte for byte the file it always was.
//!
//! Layout v2 (little-endian; v1, never deployed, is not read any more):
//!
//! | bytes | field |
//! |-------|-------|
//! | 16    | head: magic `BLT2SRPT`, version u16 (2), flags u16 (0), ds_epoch u32 (the session of every point) |
//! | 64 + len, per point | record: magic `PNT2`, n u32, kind u8 (1 full, 2 delta), 0 u8, 0 u16, base u32 (record index of the delta's base, or u32::MAX), len u32, index u32 (this record's), 0 u32, sha256 [32] (of the container), 0 u32; then the container |
//! | 80    | trailer: magic `BLT2SRPE`, count u32, 0 u32, match id [32] (the `.b5r`'s id), SHA-256 of every byte before this field [32] |
//!
//! Records are self-checking (each names its index, length and SHA-256), so a stream cut short by a crash is readable up to
//! its last whole point ([`parse_partial`]); a whole file ([`parse`]) has the trailer, whose hash covers everything before
//! it (the download's announced SHA-256, as the `.b5r`'s trailer). Both readers are strict: keys strictly increase, every
//! container's own header names the record's key and kind, a delta's base is an earlier record whose state SHA-256 is the
//! one the delta names, and the caps hold ([`POINTS_MAX`], [`POINT_MAX`] per container, [`MATCH_MAX`] per match).

use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

use crate::seed_wire::{box_head, point, BOX_BASE_SHA, BOX_STATE_SHA, SEED_BOX_HEAD, SEED_FULL_MAX};
use sha2::{Digest, Sha256};

pub const MAGIC: &[u8; 8] = b"BLT2SRPT";
pub const RECORD_MAGIC: &[u8; 4] = b"PNT2";
pub const TRAILER_MAGIC: &[u8; 8] = b"BLT2SRPE";
pub const VERSION: u16 = 2;
pub const SUFFIX: &str = ".b5p";
pub const HEAD: usize = 16;
pub const RECORD: usize = 64;
pub const TRAILER: usize = 80;
/// points of one match (a long evening has ~60 round starts in one session; the relay drops the rest)
pub const POINTS_MAX: usize = 1024;
/// one container (the SPEC_SEED full cap)
pub const POINT_MAX: usize = SEED_FULL_MAX;
/// Ruling 291 (9 Dec 2026, 100 MB instead of 16): the points of one match, every byte of the file
pub const MATCH_MAX: u64 = 100 << 20;
/// The relay keeps a full point at least every this many points: a jump decodes at most FULL_EVERY - 1 deltas, the bound
/// of the device recorder's hybrid (`app20/app/replay/replay_recorder.cpp`: every 8th point against the seed)
pub const FULL_EVERY: u32 = 8;
pub const NO_BASE: u32 = u32::MAX;
/// container kinds (the B2DZ header's byte 8)
pub const KIND_FULL: u8 = 1;
pub const KIND_DELTA: u8 = 2;

/// One point as the relay hands it over: the container's key and bytes (shared with the seed store, not copied).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct PointBox {
    pub ds_epoch: u32,
    pub n: u32,
    pub data: std::sync::Arc<Vec<u8>>,
}

/// One record of a parsed file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    pub ds_epoch: u32,
    pub n: u32,
    pub kind: u8,
    pub base: Option<usize>,
    /// the container's offset and length in the file
    pub offset: usize,
    pub len: usize,
    pub sha256: [u8; 32],
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Points {
    pub ds_epoch: u32,
    /// the trailer's match id (None: a stream without its trailer, [`parse_partial`])
    pub match_id: Option<[u8; 32]>,
    pub entries: Vec<Entry>,
    /// bytes of the head and every whole record read (a partial stream's torn tail is not counted)
    pub body: usize,
}

impl Points {
    /// The entry of the newest point at or before set `n` of session `ds_epoch` (a jump target).
    pub fn at_or_before(&self, ds_epoch: u32, n: u32) -> Option<usize> {
        self.entries.iter().rposition(|e| e.ds_epoch == ds_epoch && e.n <= n)
    }
    /// The chain to load for entry `i`: the full container first, then each delta (by entry index).
    pub fn chain(&self, i: usize) -> Vec<usize> {
        let mut v = vec![i];
        let mut k = i;
        while let Some(b) = self.entries.get(k).and_then(|e| e.base) {
            v.push(b);
            k = b;
        }
        v.reverse();
        v
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Bad {
    Empty,
    TooMany(usize),
    TooLarge(usize),
    Container(usize, &'static str),
    Order(usize),
    Base(usize),
    File(&'static str),
}

fn sha(b: &[u8]) -> [u8; 32] {
    Sha256::digest(b).into()
}

fn u16_at(b: &[u8], o: usize) -> u16 {
    u16::from_le_bytes([b[o], b[o + 1]])
}
fn u32_at(b: &[u8], o: usize) -> u32 {
    u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]])
}

/// Check one container against its key; returns (kind, base key) from its header. A delta's base is an earlier set of
/// the same session.
pub fn check_box(i: usize, ds_epoch: u32, n: u32, b: &[u8]) -> Result<(u8, Option<(u32, u32)>), Bad> {
    if b.len() < SEED_BOX_HEAD || b.len() > POINT_MAX {
        return Err(Bad::Container(i, "size"));
    }
    let h = box_head(b).ok_or(Bad::Container(i, "magic"))?;
    if h.version != 1 {
        return Err(Bad::Container(i, "version"));
    }
    if h.point != point::R {
        return Err(Bad::Container(i, "not a round start"));
    }
    if h.epoch != ds_epoch || h.n != n {
        return Err(Bad::Container(i, "key"));
    }
    if h.total as usize != b.len() {
        return Err(Bad::Container(i, "total"));
    }
    match h.kind {
        KIND_FULL => {
            if h.base_epoch != 0 || h.base_n != 0 {
                return Err(Bad::Container(i, "full with a base"));
            }
            Ok((KIND_FULL, None))
        }
        KIND_DELTA => {
            if h.base_epoch != ds_epoch || h.base_n >= n {
                return Err(Bad::Container(i, "delta base"));
            }
            Ok((KIND_DELTA, Some((h.base_epoch, h.base_n))))
        }
        _ => Err(Bad::Container(i, "kind")),
    }
}

/// What a reader or writer keeps of the records before (set and state hash): a delta's base must be one of them.
#[derive(Default)]
struct Chain {
    keys: Vec<(u32, [u8; 32])>,
}

impl Chain {
    /// The record index of a delta's base (its set and the state SHA-256 the delta names), if it is an earlier record.
    fn base_of(&self, base_n: u32, base_sha: &[u8]) -> Option<usize> {
        self.keys.iter().rposition(|(n, s)| *n == base_n && s[..] == *base_sha)
    }
}

fn head_bytes(ds_epoch: u32) -> [u8; HEAD] {
    let mut h = [0u8; HEAD];
    h[..8].copy_from_slice(MAGIC);
    h[8..10].copy_from_slice(&VERSION.to_le_bytes());
    h[12..16].copy_from_slice(&ds_epoch.to_le_bytes());
    h
}

fn record_head(i: usize, n: u32, kind: u8, base: u32, c: &[u8]) -> [u8; RECORD] {
    let mut r = [0u8; RECORD];
    r[..4].copy_from_slice(RECORD_MAGIC);
    r[4..8].copy_from_slice(&n.to_le_bytes());
    r[8] = kind;
    r[12..16].copy_from_slice(&base.to_le_bytes());
    r[16..20].copy_from_slice(&(c.len() as u32).to_le_bytes());
    r[20..24].copy_from_slice(&(i as u32).to_le_bytes());
    r[28..60].copy_from_slice(&sha(c));
    r
}

/// Read the head and the whole records up to `end`: (points, why the records stopped before `end`: None = they did not).
fn read_records(b: &[u8], end: usize) -> Result<(Points, Option<Bad>), Bad> {
    if b.len() < HEAD || &b[..8] != MAGIC {
        return Err(Bad::File("magic"));
    }
    if u16_at(b, 8) != VERSION {
        return Err(Bad::File("version"));
    }
    if u16_at(b, 10) != 0 {
        return Err(Bad::File("reserved"));
    }
    let ds_epoch = u32_at(b, 12);
    let mut entries: Vec<Entry> = Vec::new();
    let mut chain = Chain::default();
    let mut at = HEAD;
    let mut stop = None;
    while at < end {
        let e = match read_one(b, end, at, entries.len(), ds_epoch, entries.last(), &chain) {
            Ok(e) => e,
            Err(why) => {
                stop = Some(why);
                break;
            }
        };
        chain.keys.push((e.n, b[e.offset + BOX_STATE_SHA.start..e.offset + BOX_STATE_SHA.end].try_into().unwrap()));
        at = e.offset + e.len;
        entries.push(e);
    }
    Ok((Points { ds_epoch, match_id: None, entries, body: at }, stop))
}

fn read_one(b: &[u8], end: usize, at: usize, i: usize, ds_epoch: u32, prev: Option<&Entry>, chain: &Chain) -> Result<Entry, Bad> {
    if i >= POINTS_MAX {
        return Err(Bad::TooMany(i + 1));
    }
    if at + RECORD > end {
        return Err(Bad::Container(i, "torn record"));
    }
    let r = &b[at..at + RECORD];
    if &r[..4] != RECORD_MAGIC {
        return Err(Bad::Container(i, "record magic"));
    }
    let n = u32_at(r, 4);
    let kind = r[8];
    if r[9] != 0 || u16_at(r, 10) != 0 || u32_at(r, 24) != 0 || u32_at(r, 60) != 0 {
        return Err(Bad::Container(i, "record reserved"));
    }
    if u32_at(r, 20) as usize != i {
        return Err(Bad::Container(i, "record index"));
    }
    let base = u32_at(r, 12);
    let len = u32_at(r, 16) as usize;
    if !(SEED_BOX_HEAD..=POINT_MAX).contains(&len) {
        return Err(Bad::Container(i, "record length"));
    }
    let offset = at + RECORD;
    if offset + len > end {
        return Err(Bad::Container(i, "torn container"));
    }
    if (offset + len) as u64 > MATCH_MAX {
        return Err(Bad::TooLarge(offset + len));
    }
    let c = &b[offset..offset + len];
    let mut s = [0u8; 32];
    s.copy_from_slice(&r[28..60]);
    if sha(c) != s {
        return Err(Bad::Container(i, "sha"));
    }
    let (k2, base_key) = check_box(i, ds_epoch, n, c)?;
    if k2 != kind {
        return Err(Bad::Container(i, "record kind"));
    }
    if prev.is_some_and(|p| p.n >= n) {
        return Err(Bad::Order(i));
    }
    let base = match (base_key, base) {
        (None, NO_BASE) => None,
        (Some((_, bn)), ix) if (ix as usize) < i => {
            if chain.base_of(bn, &c[BOX_BASE_SHA]) != Some(ix as usize) {
                return Err(Bad::Base(i));
            }
            Some(ix as usize)
        }
        _ => return Err(Bad::Base(i)),
    };
    Ok(Entry { ds_epoch, n, kind, base, offset, len, sha256: s })
}

/// Parse and check a whole file (the trailer included).
pub fn parse(b: &[u8]) -> Result<Points, Bad> {
    if b.len() as u64 > MATCH_MAX {
        return Err(Bad::TooLarge(b.len()));
    }
    if b.len() < HEAD + TRAILER {
        return Err(Bad::File("short"));
    }
    let body = b.len() - TRAILER;
    let t = &b[body..];
    if &t[..8] != TRAILER_MAGIC || u32_at(t, 12) != 0 {
        return Err(Bad::File("trailer"));
    }
    if sha(&b[..b.len() - 32]) != t[48..80] {
        return Err(Bad::File("trailer sha"));
    }
    let (mut p, stop) = read_records(b, body)?;
    if let Some(why) = stop {
        return Err(why);
    }
    if p.body != body {
        return Err(Bad::File("length"));
    }
    if p.entries.is_empty() {
        return Err(Bad::Empty);
    }
    if u32_at(t, 8) as usize != p.entries.len() {
        return Err(Bad::File("count"));
    }
    let mut id = [0u8; 32];
    id.copy_from_slice(&t[16..48]);
    p.match_id = Some(id);
    Ok(p)
}

/// A stream without its trailer (a server that stopped while a match was recorded): every whole record up to the first
/// torn or bad one. A torn tail is never an error; only a head that is not ours is.
pub fn parse_partial(b: &[u8]) -> Result<Points, Bad> {
    let end = b.len().min(MATCH_MAX as usize);
    read_records(b, end).map(|x| x.0)
}

/// The container bytes of entry `i` of a parsed file.
pub fn container<'a>(b: &'a [u8], p: &Points, i: usize) -> &'a [u8] {
    let e = &p.entries[i];
    &b[e.offset..e.offset + e.len]
}

/// The trailer of a whole file on disk, read cheaply (the store's index): (count, match id, the hash it announces, file
/// length). None when the file has no trailer of ours (a stream cut short, a foreign file).
pub fn read_trailer(path: &Path) -> Option<(u32, [u8; 32], [u8; 32], u64)> {
    use std::io::{Read, Seek, SeekFrom};
    let mut f = fs::File::open(path).ok()?;
    let len = f.metadata().ok()?.len();
    if len < (HEAD + RECORD + SEED_BOX_HEAD + TRAILER) as u64 || len > MATCH_MAX {
        return None;
    }
    let mut h = [0u8; HEAD];
    f.read_exact(&mut h).ok()?;
    if &h[..8] != MAGIC || u16_at(&h, 8) != VERSION {
        return None;
    }
    let mut t = [0u8; TRAILER];
    f.seek(SeekFrom::Start(len - TRAILER as u64)).ok()?;
    f.read_exact(&mut t).ok()?;
    if &t[..8] != TRAILER_MAGIC || u32_at(&t, 12) != 0 || u32_at(&t, 8) == 0 {
        return None;
    }
    Some((u32_at(&t, 8), t[16..48].try_into().unwrap(), t[48..80].try_into().unwrap(), len))
}

/// Why a point was not written to a stream.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Skip {
    /// the container fails its own checks (key, kind, size)
    Container,
    /// another session than the stream's, or not after the newest point
    Order,
    /// a delta whose base is not a point of the stream
    NoBase,
    /// [`MATCH_MAX`] or [`POINTS_MAX`] reached
    Full,
    /// the disk refused a write (the stream is broken: nothing more is written to it)
    Io,
}

/// One match's points on their way to disk (the replay writer's; `replay_store`). Memory: the set and state hash of each
/// point written (36 bytes each) and a running SHA-256; never a container after its write.
pub struct Stream {
    path: PathBuf,
    f: Option<fs::File>,
    ds_epoch: u32,
    chain: Chain,
    bytes: u64,
    hash: Sha256,
    broken: bool,
}

impl Stream {
    /// Create the stream file (`path`; an old file of the same name is replaced) with its head.
    pub fn create(path: PathBuf, ds_epoch: u32) -> io::Result<Stream> {
        let mut o = fs::OpenOptions::new();
        o.write(true).create(true).truncate(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            o.mode(0o600);
        }
        let mut f = o.open(&path)?;
        let h = head_bytes(ds_epoch);
        f.write_all(&h)?;
        let mut hash = Sha256::new();
        hash.update(h);
        Ok(Stream { path, f: Some(f), ds_epoch, chain: Chain::default(), bytes: HEAD as u64, hash, broken: false })
    }

    pub fn ds_epoch(&self) -> u32 {
        self.ds_epoch
    }
    pub fn count(&self) -> usize {
        self.chain.keys.len()
    }
    /// bytes on disk (the head and the records; the trailer comes with [`Stream::finish`])
    pub fn bytes(&self) -> u64 {
        self.bytes
    }
    pub fn path(&self) -> &Path {
        &self.path
    }
    /// The newest point's set and state hash.
    pub fn last(&self) -> Option<(u32, [u8; 32])> {
        self.chain.keys.last().copied()
    }

    /// Append one point (written to the file at once). A refused point changes nothing.
    pub fn append(&mut self, p: &PointBox) -> Result<(), Skip> {
        if self.broken {
            return Err(Skip::Io);
        }
        let i = self.chain.keys.len();
        let Ok((kind, base_key)) = check_box(i, p.ds_epoch, p.n, &p.data) else { return Err(Skip::Container) };
        if p.ds_epoch != self.ds_epoch || self.chain.keys.last().is_some_and(|(n, _)| *n >= p.n) {
            return Err(Skip::Order);
        }
        let base = match base_key {
            None => NO_BASE,
            Some((_, bn)) => match self.chain.base_of(bn, &p.data[BOX_BASE_SHA]) {
                Some(ix) => ix as u32,
                None => return Err(Skip::NoBase),
            },
        };
        let add = (RECORD + p.data.len()) as u64;
        if i >= POINTS_MAX || self.bytes + add + TRAILER as u64 > MATCH_MAX {
            return Err(Skip::Full);
        }
        let r = record_head(i, p.n, kind, base, &p.data);
        let Some(f) = self.f.as_mut() else { return Err(Skip::Io) };
        if f.write_all(&r).and_then(|_| f.write_all(&p.data)).is_err() {
            self.broken = true;
            return Err(Skip::Io);
        }
        self.hash.update(r);
        self.hash.update(&p.data[..]);
        self.bytes += add;
        self.chain.keys.push((p.n, p.data[BOX_STATE_SHA].try_into().unwrap()));
        Ok(())
    }

    /// The trailer (match id, the hash of every byte before it), synced, renamed to `dest`: Ok((file bytes, the hash)).
    /// A stream with no point, or a broken one, is removed (Err); `dest` is then untouched.
    pub fn finish(mut self, match_id: &[u8; 32], dest: &Path) -> io::Result<(u64, [u8; 32])> {
        let res = (|| {
            if self.broken || self.chain.keys.is_empty() {
                return Err(io::Error::other("no point"));
            }
            let mut f = self.f.take().ok_or_else(|| io::Error::other("closed"))?;
            let mut t = [0u8; TRAILER - 32];
            t[..8].copy_from_slice(TRAILER_MAGIC);
            t[8..12].copy_from_slice(&(self.chain.keys.len() as u32).to_le_bytes());
            t[16..48].copy_from_slice(match_id);
            self.hash.update(t);
            let h: [u8; 32] = self.hash.clone().finalize().into();
            f.write_all(&t)?;
            f.write_all(&h)?;
            f.sync_all()?;
            drop(f);
            fs::rename(&self.path, dest)?;
            Ok((self.bytes + TRAILER as u64, h))
        })();
        if res.is_err() {
            let _ = fs::remove_file(&self.path);
        }
        res
    }

    /// Drop the stream and its file.
    pub fn abort(mut self) {
        self.f.take();
        let _ = fs::remove_file(&self.path);
    }
}

/// Build a whole file from the points of one match through a [`Stream`] in the temporary folder (tests and tools; the
/// server streams). Points the stream refuses are left out (counted in the second value); None when none is left.
pub fn build(match_id: &[u8; 32], pts: &[PointBox]) -> (Option<Vec<u8>>, usize) {
    let Some(first) = pts.first() else { return (None, 0) };
    let dir = std::env::temp_dir();
    let seq = BUILD_SEQ.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let tmp = dir.join(format!("blt2-b5p-build-{}-{}.part", std::process::id(), seq));
    let dst = dir.join(format!("blt2-b5p-build-{}-{}.b5p", std::process::id(), seq));
    let Ok(mut s) = Stream::create(tmp, first.ds_epoch) else { return (None, pts.len()) };
    let mut dropped = 0;
    for p in pts {
        if s.append(p).is_err() {
            dropped += 1;
        }
    }
    let out = s.finish(match_id, &dst).ok().and_then(|_| fs::read(&dst).ok());
    let _ = fs::remove_file(&dst);
    (out, dropped)
}

static BUILD_SEQ: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    /// A B2DZ-shaped container (only the header fields this module reads are meaningful).
    pub fn fake_box(kind: u8, epoch: u32, n: u32, base: Option<(u32, u32, [u8; 32])>, state: u8, body: usize) -> Vec<u8> {
        let mut b = vec![0u8; SEED_BOX_HEAD + body];
        b[..4].copy_from_slice(b"B2DZ");
        b[4..6].copy_from_slice(&1u16.to_le_bytes());
        b[8] = kind;
        b[9] = point::R;
        b[12..16].copy_from_slice(&epoch.to_le_bytes());
        b[16..20].copy_from_slice(&n.to_le_bytes());
        b[BOX_STATE_SHA].copy_from_slice(&[state; 32]);
        if let Some((be, bn, bs)) = base {
            b[56..60].copy_from_slice(&be.to_le_bytes());
            b[60..64].copy_from_slice(&bn.to_le_bytes());
            b[BOX_BASE_SHA].copy_from_slice(&bs);
        }
        let total = b.len() as u32;
        b[108..112].copy_from_slice(&total.to_le_bytes());
        for (i, x) in b[SEED_BOX_HEAD..].iter_mut().enumerate() {
            *x = (i as u8).wrapping_mul(31).wrapping_add(state);
        }
        b
    }

    fn pb(v: Vec<u8>, e: u32, n: u32) -> PointBox {
        PointBox { ds_epoch: e, n, data: Arc::new(v) }
    }

    /// a full point, then a chain of deltas each against the point before (the relay's order)
    fn chain() -> Vec<PointBox> {
        let r0 = fake_box(KIND_FULL, 7, 100, None, 1, 3000);
        let d1 = fake_box(KIND_DELTA, 7, 900, Some((7, 100, [1; 32])), 2, 400);
        let d2 = fake_box(KIND_DELTA, 7, 1800, Some((7, 900, [2; 32])), 3, 500);
        let d3 = fake_box(KIND_DELTA, 7, 2700, Some((7, 1800, [3; 32])), 4, 300);
        vec![pb(r0, 7, 100), pb(d1, 7, 900), pb(d2, 7, 1800), pb(d3, 7, 2700)]
    }

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("blt2-rp-{}-{}", std::process::id(), name));
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn round_trip_and_chain() {
        let id = [9u8; 32];
        let pts = chain();
        let (f, dropped) = build(&id, &pts);
        let f = f.unwrap();
        assert_eq!(dropped, 0);
        let p = parse(&f).unwrap();
        assert_eq!(p.match_id, Some(id));
        assert_eq!(p.ds_epoch, 7);
        assert_eq!(p.entries.len(), 4);
        for (i, e) in p.entries.iter().enumerate() {
            assert_eq!(container(&f, &p, i), &pts[i].data[..]);
            assert_eq!((e.ds_epoch, e.n), (pts[i].ds_epoch, pts[i].n));
        }
        assert_eq!(p.chain(3), vec![0, 1, 2, 3]);
        assert_eq!(p.chain(1), vec![0, 1]);
        assert_eq!(p.at_or_before(7, 2000), Some(2));
        assert_eq!(p.at_or_before(7, 99), None);
        assert_eq!(p.at_or_before(8, 5000), None);
        // the trailer as the store's index reads it
        let d = scratch("trailer");
        fs::write(d.join("x.b5p"), &f).unwrap();
        let (count, mid, h, len) = read_trailer(&d.join("x.b5p")).unwrap();
        assert_eq!((count, mid, len), (4, id, f.len() as u64));
        assert_eq!(h[..], f[f.len() - 32..]);
        assert_eq!(h, sha(&f[..f.len() - 32]), "the announced hash covers every byte before it");
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn the_stream_drops_bad_points_and_keeps_writing() {
        let id = [1u8; 32];
        let mut pts = chain();
        // an orphan delta (base not kept), a repeat, a J container, a delta naming the right key with the wrong state,
        // a point of another session
        pts.insert(1, pb(fake_box(KIND_DELTA, 7, 500, Some((7, 50, [1; 32])), 9, 10), 7, 500));
        pts.push(pts[4].clone());
        let mut j = fake_box(KIND_DELTA, 7, 3000, Some((7, 2700, [4; 32])), 5, 10);
        j[9] = point::J;
        pts.push(pb(j, 7, 3000));
        pts.push(pb(fake_box(KIND_DELTA, 7, 3600, Some((7, 2700, [7; 32])), 6, 10), 7, 3600));
        pts.push(pb(fake_box(KIND_FULL, 8, 4000, None, 6, 10), 8, 4000));
        let (f, dropped) = build(&id, &pts);
        assert_eq!(dropped, 5);
        assert_eq!(parse(&f.unwrap()).unwrap().entries.len(), 4);
        assert_eq!(build(&id, &[]).0, None);
    }

    #[test]
    fn parse_is_strict() {
        let (f, _) = build(&[3u8; 32], &chain());
        let f = f.unwrap();
        // every single-byte change is refused (the trailer covers all; re-sealed changes hit the field checks)
        for i in (0..f.len()).step_by(7) {
            let mut g = f.clone();
            g[i] ^= 0x40;
            assert!(parse(&g).is_err(), "byte {i}");
        }
        let reseal = |mut g: Vec<u8>| {
            let l = g.len();
            let t = sha(&g[..l - 32]);
            g[l - 32..].copy_from_slice(&t);
            g
        };
        // re-sealed: a reserved byte, a base pointing forward, a full point with a base, a record index, the count
        let mut g = f.clone();
        g[HEAD + 9] = 1;
        assert!(matches!(parse(&reseal(g)), Err(Bad::Container(0, _))));
        let r1 = HEAD + RECORD + SEED_BOX_HEAD + 3000; // record 1 (after the full point's container)
        let mut g = f.clone();
        g[r1 + 12..r1 + 16].copy_from_slice(&2u32.to_le_bytes());
        assert_eq!(parse(&reseal(g)), Err(Bad::Base(1)));
        let mut g = f.clone();
        g[HEAD + 12..HEAD + 16].copy_from_slice(&0u32.to_le_bytes());
        assert_eq!(parse(&reseal(g)), Err(Bad::Base(0)));
        let mut g = f.clone();
        g[HEAD + 20] = 1;
        assert!(matches!(parse(&reseal(g)), Err(Bad::Container(0, "record index"))));
        let mut g = f.clone();
        let l = g.len();
        g[l - TRAILER + 8] = 3;
        assert_eq!(parse(&reseal(g)), Err(Bad::File("count")));
        assert!(parse(&f[..HEAD]).is_err());
    }

    /// Crash recovery: a stream cut anywhere reads back every whole point before the cut, never more, never an error.
    #[test]
    fn a_cut_stream_reads_up_to_its_last_whole_point() {
        let pts = chain();
        let (f, _) = build(&[2u8; 32], &pts);
        let f = f.unwrap();
        let p = parse(&f).unwrap();
        let ends: Vec<usize> = p.entries.iter().map(|e| e.offset + e.len).collect();
        for cut in HEAD..f.len() - TRAILER {
            let q = parse_partial(&f[..cut]).unwrap();
            let whole = ends.iter().filter(|e| **e <= cut).count();
            assert_eq!(q.entries.len(), whole, "cut at {cut}");
            assert_eq!(q.match_id, None);
            assert!(parse(&f[..cut]).is_err());
            for (i, e) in q.entries.iter().enumerate() {
                assert_eq!(e, &p.entries[i]);
            }
        }
        assert!(parse_partial(b"BLT2SRP2 junk").is_err());
    }

    /// The stream writes every point at once (the file grows point by point; nothing is kept back), counts every byte
    /// against MATCH_MAX and refuses what would pass it.
    #[test]
    fn the_stream_writes_through_and_holds_the_cap() {
        let d = scratch("stream");
        let mut s = Stream::create(d.join("s.part"), 7).unwrap();
        let mut size = HEAD as u64;
        for (k, p) in chain().iter().enumerate() {
            s.append(p).unwrap();
            size += (RECORD + p.data.len()) as u64;
            assert_eq!(fs::metadata(d.join("s.part")).unwrap().len(), size, "point {k} is on disk");
            assert_eq!(s.bytes(), size);
        }
        s.abort();
        // the cap: full points of 4 MiB until the next would pass MATCH_MAX (100 MiB with the trailer)
        let mut s2 = Stream::create(d.join("big.part"), 9).unwrap();
        let mut n = 0u32;
        let mut stored = 0;
        loop {
            n += 10;
            let b = fake_box(KIND_FULL, 9, n, None, n as u8, POINT_MAX - SEED_BOX_HEAD);
            match s2.append(&pb(b, 9, n)) {
                Ok(()) => stored += 1,
                Err(Skip::Full) => break,
                Err(e) => panic!("{e:?}"),
            }
        }
        assert_eq!(stored, ((MATCH_MAX - (HEAD + TRAILER) as u64) / (RECORD + POINT_MAX) as u64) as usize);
        let (len, _) = s2.finish(&[4; 32], &d.join("big.b5p")).unwrap();
        assert!(len <= MATCH_MAX);
        assert_eq!(fs::metadata(d.join("big.b5p")).unwrap().len(), len);
        let b = fs::read(d.join("big.b5p")).unwrap();
        assert_eq!(parse(&b).unwrap().entries.len(), stored);
        // an empty stream leaves nothing; an aborted one neither
        let s3 = Stream::create(d.join("e.part"), 1).unwrap();
        assert!(s3.finish(&[0; 32], &d.join("e.b5p")).is_err());
        assert!(!d.join("e.part").exists() && !d.join("e.b5p").exists());
        let s4 = Stream::create(d.join("a.part"), 1).unwrap();
        s4.abort();
        assert!(!d.join("a.part").exists());
        let _ = fs::remove_dir_all(&d);
    }

    /// Real containers (`BLT2_RPNT_BOXES=DIR` with the `R_*.b2dz` / `P_*.b2dz` a durum gate run wrote): the first R and
    /// the host's replay points stream into one file that parses back byte for byte. Skipped without the variable (the
    /// containers hold game state: never in the repository).
    #[test]
    fn recorded_containers() {
        let Ok(dir) = std::env::var("BLT2_RPNT_BOXES") else { return };
        let mut all = Vec::new();
        for e in fs::read_dir(&dir).unwrap().flatten() {
            let name = e.file_name().to_string_lossy().to_string();
            if !(name.starts_with("R_") || name.starts_with("P_")) {
                continue;
            }
            let data = fs::read(e.path()).unwrap();
            let Some(h) = box_head(&data) else { continue };
            all.push((name.starts_with("P_"), pb(data, h.epoch, h.n)));
        }
        assert!(all.iter().any(|x| !x.0), "no R container in {dir}");
        all.sort_by_key(|(d, p)| (p.ds_epoch, p.n, !*d));
        // the relay's choice: the first R full, then the delta of every later round start
        let mut pts: Vec<PointBox> = Vec::new();
        for (delta, p) in all {
            if pts.last().is_some_and(|q| q.n == p.n) || (!delta && !pts.is_empty()) || (delta && pts.is_empty()) {
                continue;
            }
            pts.push(p);
        }
        let (f, dropped) = build(&[5u8; 32], &pts);
        assert_eq!(dropped, 0);
        let f = f.unwrap();
        let p = parse(&f).unwrap();
        assert_eq!(p.entries.len(), pts.len());
        for (i, r) in pts.iter().enumerate() {
            assert_eq!(container(&f, &p, i), &r.data[..]);
        }
    }
}
