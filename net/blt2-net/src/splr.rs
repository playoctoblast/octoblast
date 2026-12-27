//! SEY-6: SPLR v1, the spectator set codec (docs/v31/SEY_PROTOCOL.md §7 on
//! `w9/sey4`, frozen; the format text of `w1_SEY3.md` §7.1 made normative).
//!
//! A chunk is up to 600 consecutive composed sets, encoded from a reset
//! state: a sparse per-seat delta against each seat's previous record, the
//! RNG word (bytes 12..15 of a 32-byte record) once per set as a number of
//! LCG steps, runs of idle sets as one record, varint headers. No entropy
//! stage (ruling 140 item 8). The relay encodes ([`Encoder`], plugged into
//! the store through [`crate::spect_codec::Splr1`]); the apps decode (the
//! C++ twin `app20/spect/splr.{h,cpp}`); this crate's [`Decoder`] serves
//! the tests and the synthetic spectator. Both must reproduce the 13
//! golden vectors of `tests/golden/splr_v1_vectors.txt` byte for byte.
//!
//! The decoder is strict and bounded for hostile input: every read is
//! bounds-checked, every varint is length- and overflow-checked and must be
//! minimal, every size is checked against 508 before any copy, and every
//! form the canonical encoder never produces is refused (§7.1 plus: seat
//! mask bits beyond the present seats, change-mask bits beyond data_len,
//! an empty change mask, a run k > 0 outside RNG mode, a run longer than
//! the sets left in the record, E after the chunk start without an epoch
//! change, a non-minimal varint). The C++ decoder applies the same rules. It never allocates more than the caller's
//! `count` sets of at most 508 bytes each, and never panics.

/// One set as the codec sees it (the canonical input of the vectors).
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Set {
    pub epoch: u32,
    pub n: u32,
    /// bit a = aid a present (bits 8-15 always zero)
    pub bitmap: u16,
    pub data_len: u16,
    /// popcount(bitmap) x data_len bytes, aid order
    pub data: Vec<u8>,
}

impl Set {
    /// The vectors' canonical serialisation (u32le epoch, u32le n, u16le
    /// bitmap, u16le data_len, data).
    pub fn canonical(&self, out: &mut Vec<u8>) {
        out.extend_from_slice(&self.epoch.to_le_bytes());
        out.extend_from_slice(&self.n.to_le_bytes());
        out.extend_from_slice(&self.bitmap.to_le_bytes());
        out.extend_from_slice(&self.data_len.to_le_bytes());
        out.extend_from_slice(&self.data);
    }
}

pub const F_E: u8 = 0x01;
pub const F_B: u8 = 0x02;
pub const F_L: u8 = 0x04;
pub const F_N: u8 = 0x08;
pub const F_RNG: u8 = 0x10;
pub const F_RUN: u8 = 0x20;
/// RNG escape: the raw word follows.
pub const K_ESC: u8 = 254;
/// Largest LCG step count coded as a count (and largest run k).
pub const K_MAX: u8 = 253;
/// Largest record (and largest set payload): DS_DATA_MAX.
pub const REC_MAX: usize = 508;
/// Sets per chunk (SPEC_OPEN.chunk_sets).
pub const CHUNK_SETS: u32 = 600;
/// One set plus the run flush before it encode to at most this many bytes
/// (§7.3: header 14, RNG 5, seat mask 1, 8 seats x (9 + 54) = 504 or
/// 1 seat x 508, run 7); checked by a property test.
pub const SET_ENC_MAX: usize = 603;

#[inline]
pub fn lcg(x: u32) -> u32 {
    x.wrapping_mul(0x5D58_8B65).wrapping_add(0x0026_9EC3)
}

/// LCG steps from `a` to `b`: 0 when equal, 1..=253, else None.
fn steps(a: u32, b: u32) -> Option<u8> {
    if a == b {
        return Some(0);
    }
    let mut x = a;
    for k in 1..=K_MAX {
        x = lcg(x);
        if x == b {
            return Some(k);
        }
    }
    None
}

fn put_varint(o: &mut Vec<u8>, mut v: u64) {
    while v >= 0x80 {
        o.push((v as u8 & 0x7F) | 0x80);
        v >>= 7;
    }
    o.push(v as u8);
}

fn varint_len(mut v: u64) -> usize {
    let mut n = 1;
    while v >= 0x80 {
        v >>= 7;
        n += 1;
    }
    n
}

fn rng_mode(bitmap: u8, data_len: u16) -> bool {
    data_len == 32 && bitmap != 0
}

#[inline]
fn rd_u32(b: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

/// Why an input set cannot be encoded (the relay's capture never produces
/// one: its sets pass `ds_slots_ok`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum EncError {
    /// bitmap above 0xFF
    Bitmap,
    /// data_len above 508, or popcount x data_len above 508
    Size,
    /// data length is not popcount x data_len
    DataLen,
    /// the same (epoch, n) as the previous set (dn = 0 has no form)
    Repeat,
}

/// The canonical SPLR v1 encoder (§7.2). One per relay room and session.
#[derive(Clone)]
pub struct Encoder {
    first: bool,
    pe: u32,
    pn: u32,
    pb: u8,
    pd: u16,
    prng: u32,
    prev: [[u8; REC_MAX]; 8],
    /// open run (k, m)
    run: Option<(u8, u32)>,
}

impl Default for Encoder {
    fn default() -> Self {
        Encoder { first: true, pe: 0, pn: 0, pb: 0, pd: 0, prng: 0, prev: [[0; REC_MAX]; 8], run: None }
    }
}

impl Encoder {
    pub fn new() -> Self {
        Self::default()
    }

    /// Chunk start: the next set is encoded from the reset state.
    pub fn reset(&mut self) {
        *self = Encoder::default();
    }

    /// Bytes [`Encoder::flush`] would append now (the open run).
    pub fn pending_len(&self) -> usize {
        self.run.map_or(0, |(_, m)| 2 + varint_len(m as u64))
    }

    /// End the open run (batch end, chunk end).
    pub fn flush(&mut self, out: &mut Vec<u8>) {
        if let Some((k, m)) = self.run.take() {
            out.push(F_RUN);
            out.push(k);
            put_varint(out, m as u64);
        }
    }

    /// Encode one set, appending to `out` (nothing while it extends a run).
    /// On an error nothing is appended and the state is unchanged.
    pub fn push(&mut self, epoch: u32, n: u32, bitmap: u16, data_len: u16, data: &[u8], out: &mut Vec<u8>) -> Result<(), EncError> {
        if bitmap > 0xFF {
            return Err(EncError::Bitmap);
        }
        let b = bitmap as u8;
        let seats = b.count_ones() as usize;
        let dl = data_len as usize;
        if dl > REC_MAX || seats * dl > REC_MAX {
            return Err(EncError::Size);
        }
        if data.len() != seats * dl {
            return Err(EncError::DataLen);
        }
        let e_f = self.first || epoch != self.pe;
        let b_f = self.first || b != self.pb;
        let l_f = self.first || data_len != self.pd;
        let dn = if e_f { 0 } else { n.wrapping_sub(self.pn) };
        let n_f = !e_f && dn != 1;
        if !e_f && dn == 0 {
            return Err(EncError::Repeat);
        }
        if l_f && !self.first {
            self.prev = [[0; REC_MAX]; 8];
        }
        let rm = rng_mode(b, data_len);
        let srng = if rm { rd_u32(data, 12) } else { self.prng };
        let mut seatmask = 0u8;
        let mut cms = [0u64; 8];
        let mut i = 0usize;
        for a in 0..8 {
            if b >> a & 1 == 0 {
                continue;
            }
            let r = &data[i * dl..(i + 1) * dl];
            let mut exp = [0u8; REC_MAX];
            exp[..dl].copy_from_slice(&self.prev[a][..dl]);
            if rm {
                exp[12..16].copy_from_slice(&srng.to_le_bytes());
            }
            let changed = if dl <= 64 {
                let mut m = 0u64;
                for q in 0..dl {
                    if r[q] != exp[q] {
                        m |= 1 << q;
                    }
                }
                cms[i] = m;
                m != 0
            } else {
                r != &exp[..dl]
            };
            if changed {
                seatmask |= 1 << i;
            }
            i += 1;
        }
        let k = if rm { steps(self.prng, srng) } else { Some(0) };
        let idle = !self.first && !e_f && !b_f && !l_f && dn == 1 && seatmask == 0 && k.is_some();
        if idle {
            let k = k.unwrap_or(0);
            match self.run.as_mut() {
                Some((rk, m)) if *rk == k => *m += 1,
                _ => {
                    self.flush(out);
                    self.run = Some((k, 1));
                }
            }
            self.pn = n;
            self.prng = srng;
            return Ok(());
        }
        self.flush(out);
        let mut flags = 0u8;
        if e_f {
            flags |= F_E;
        }
        if b_f {
            flags |= F_B;
        }
        if l_f {
            flags |= F_L;
        }
        if n_f {
            flags |= F_N;
        }
        let rng_f = rm && srng != self.prng;
        if rng_f {
            flags |= F_RNG;
        }
        out.push(flags);
        if e_f {
            put_varint(out, epoch as u64);
            put_varint(out, n as u64);
        } else if n_f {
            put_varint(out, dn as u64);
        }
        if b_f {
            out.push(b);
        }
        if l_f {
            put_varint(out, data_len as u64);
        }
        if rng_f {
            match k {
                Some(k) if k >= 1 => out.push(k),
                _ => {
                    out.push(K_ESC);
                    out.extend_from_slice(&srng.to_le_bytes());
                }
            }
        }
        if seats > 0 {
            out.push(seatmask);
        }
        let mut i = 0usize;
        for a in 0..8 {
            if b >> a & 1 == 0 {
                continue;
            }
            let r = &data[i * dl..(i + 1) * dl];
            if seatmask >> i & 1 != 0 {
                if dl <= 64 {
                    put_varint(out, cms[i]);
                    for q in 0..dl {
                        if cms[i] >> q & 1 != 0 {
                            out.push(r[q]);
                        }
                    }
                } else {
                    out.extend_from_slice(r);
                }
            }
            self.prev[a][..dl].copy_from_slice(r);
            self.prev[a][dl..].fill(0);
            i += 1;
        }
        self.first = false;
        self.pe = epoch;
        self.pn = n;
        self.pb = b;
        self.pd = data_len;
        self.prng = srng;
        Ok(())
    }
}

/// Why a decode failed (the spectator sends BYE PROTOCOL, §10).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecError {
    Truncated,
    Varint,
    /// a RUN record whose flags are not 0x20, or at a chunk start
    Run,
    /// run k > 253, m = 0, k > 0 outside RNG mode, or longer than the record
    RunArgs,
    /// flag bits 6-7
    Flags,
    /// first record of a chunk without E, B and L
    ChunkStart,
    /// E after the chunk start with an unchanged epoch
    Epoch,
    /// dn < 2 under N
    Dn,
    /// data_len above 508 or popcount x data_len above 508
    Size,
    /// RNG flag outside RNG mode
    RngFlag,
    /// RNG k = 0 or 255
    K,
    /// seat mask bits beyond the present seats
    SeatMask,
    /// change mask empty or with bits beyond data_len
    ChangeMask,
    /// data left over at the end of the record
    LeftOver,
    /// count = 0 or above 600
    Count,
}

/// SPLR v1 decoder. Keeps its state across the batches (records) of one
/// chunk; [`Decoder::reset`] at every chunk start.
#[derive(Clone)]
pub struct Decoder {
    first: bool,
    pe: u32,
    pn: u32,
    pb: u8,
    pd: u16,
    prng: u32,
    prev: [[u8; REC_MAX]; 8],
    left: u32,
    rk: u8,
}

impl Default for Decoder {
    fn default() -> Self {
        Decoder { first: true, pe: 0, pn: 0, pb: 0, pd: 0, prng: 0, prev: [[0; REC_MAX]; 8], left: 0, rk: 0 }
    }
}

impl std::fmt::Debug for Decoder {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Decoder").field("first", &self.first).field("pe", &self.pe).field("pn", &self.pn).finish()
    }
}

struct Rd<'a> {
    b: &'a [u8],
    p: usize,
}

impl Rd<'_> {
    fn u8(&mut self) -> Result<u8, DecError> {
        let x = *self.b.get(self.p).ok_or(DecError::Truncated)?;
        self.p += 1;
        Ok(x)
    }
    /// Minimal unsigned LEB128 of at most `bits` bits.
    fn varint(&mut self, bits: u32) -> Result<u64, DecError> {
        let mut v = 0u64;
        let mut sh = 0u32;
        loop {
            let x = self.u8()?;
            let low = (x & 0x7F) as u64;
            if sh >= bits || (bits - sh < 7 && low >> (bits - sh) != 0) {
                return Err(DecError::Varint);
            }
            v |= low << sh;
            if x & 0x80 == 0 {
                if x == 0 && sh > 0 {
                    return Err(DecError::Varint); // not minimal
                }
                return Ok(v);
            }
            sh += 7;
        }
    }
    fn v32(&mut self) -> Result<u32, DecError> {
        Ok(self.varint(32)? as u32)
    }
}

impl Decoder {
    pub fn new() -> Self {
        Self::default()
    }

    /// Chunk start (SPEC_SETS CHUNK_START, or a batch of another chunk).
    pub fn reset(&mut self) {
        *self = Decoder::default();
    }

    /// Decode exactly `count` sets (1..=600) from `data`, which must be
    /// consumed exactly (a run may not reach past the record). On an error
    /// the decoder state is unspecified: reset before reusing it.
    pub fn decode(&mut self, data: &[u8], count: usize, out: &mut Vec<Set>) -> Result<(), DecError> {
        if count == 0 || count > CHUNK_SETS as usize {
            return Err(DecError::Count);
        }
        let mut rd = Rd { b: data, p: 0 };
        out.reserve(count);
        for i in 0..count {
            let s = self.one(&mut rd, count - i)?;
            out.push(s);
        }
        if rd.p != data.len() || self.left != 0 {
            return Err(DecError::LeftOver);
        }
        Ok(())
    }

    fn idle(&mut self) -> Set {
        let n = self.pn.wrapping_add(1);
        let dl = self.pd as usize;
        let rm = rng_mode(self.pb, self.pd);
        let mut srng = self.prng;
        if rm {
            for _ in 0..self.rk {
                srng = lcg(srng);
            }
        }
        let mut data = Vec::with_capacity(self.pb.count_ones() as usize * dl);
        for a in 0..8 {
            if self.pb >> a & 1 == 0 {
                continue;
            }
            if rm {
                self.prev[a][12..16].copy_from_slice(&srng.to_le_bytes());
            }
            data.extend_from_slice(&self.prev[a][..dl]);
        }
        self.pn = n;
        self.prng = srng;
        self.left -= 1;
        Set { epoch: self.pe, n, bitmap: self.pb as u16, data_len: self.pd, data }
    }

    /// One set; `remaining` = sets still to decode in this record.
    fn one(&mut self, rd: &mut Rd, remaining: usize) -> Result<Set, DecError> {
        if self.left > 0 {
            return Ok(self.idle());
        }
        let flags = rd.u8()?;
        if flags & F_RUN != 0 {
            if flags != F_RUN || self.first {
                return Err(DecError::Run);
            }
            let k = rd.u8()?;
            let m = rd.v32()?;
            if k > K_MAX || m == 0 || m as usize > remaining || (k != 0 && !rng_mode(self.pb, self.pd)) {
                return Err(DecError::RunArgs);
            }
            self.rk = k;
            self.left = m;
            return Ok(self.idle());
        }
        if flags & 0xC0 != 0 {
            return Err(DecError::Flags);
        }
        if self.first && flags & (F_E | F_B | F_L) != (F_E | F_B | F_L) {
            return Err(DecError::ChunkStart);
        }
        let (mut e, mut n, mut b, mut l) = (self.pe, self.pn.wrapping_add(1), self.pb, self.pd);
        if flags & F_E != 0 {
            e = rd.v32()?;
            n = rd.v32()?;
            if !self.first && e == self.pe {
                return Err(DecError::Epoch);
            }
        } else if flags & F_N != 0 {
            let dn = rd.v32()?;
            if dn < 2 {
                return Err(DecError::Dn);
            }
            n = self.pn.wrapping_add(dn);
        }
        if flags & F_B != 0 {
            b = rd.u8()?;
        }
        if flags & F_L != 0 {
            let v = rd.v32()?;
            if v as usize > REC_MAX {
                return Err(DecError::Size);
            }
            l = v as u16;
        }
        let dl = l as usize;
        let seats = b.count_ones() as usize;
        if seats * dl > REC_MAX {
            return Err(DecError::Size);
        }
        if flags & F_L != 0 && !self.first {
            self.prev = [[0; REC_MAX]; 8];
        }
        let rm = rng_mode(b, l);
        let mut srng = self.prng;
        if flags & F_RNG != 0 {
            if !rm {
                return Err(DecError::RngFlag);
            }
            let k = rd.u8()?;
            if k == K_ESC {
                let w = [rd.u8()?, rd.u8()?, rd.u8()?, rd.u8()?];
                srng = u32::from_le_bytes(w);
            } else if (1..=K_MAX).contains(&k) {
                for _ in 0..k {
                    srng = lcg(srng);
                }
            } else {
                return Err(DecError::K);
            }
        }
        let seatmask = if seats > 0 { rd.u8()? } else { 0 };
        if seats < 8 && seatmask >> seats != 0 {
            return Err(DecError::SeatMask);
        }
        let mut data = vec![0u8; seats * dl];
        let mut i = 0usize;
        for a in 0..8 {
            if b >> a & 1 == 0 {
                continue;
            }
            let r = &mut data[i * dl..(i + 1) * dl];
            r.copy_from_slice(&self.prev[a][..dl]);
            if rm {
                r[12..16].copy_from_slice(&srng.to_le_bytes());
            }
            if seatmask >> i & 1 != 0 {
                if dl <= 64 {
                    let cm = rd.varint(64)?;
                    if cm == 0 || (dl < 64 && cm >> dl != 0) {
                        return Err(DecError::ChangeMask);
                    }
                    for (q, byte) in r.iter_mut().enumerate() {
                        if cm >> q & 1 != 0 {
                            *byte = rd.u8()?;
                        }
                    }
                } else {
                    for byte in r.iter_mut() {
                        *byte = rd.u8()?;
                    }
                }
            }
            i += 1;
        }
        let mut i = 0usize;
        for a in 0..8 {
            if b >> a & 1 == 0 {
                continue;
            }
            self.prev[a][..dl].copy_from_slice(&data[i * dl..(i + 1) * dl]);
            self.prev[a][dl..].fill(0);
            i += 1;
        }
        self.first = false;
        self.pe = e;
        self.pn = n;
        self.pb = b;
        self.pd = l;
        self.prng = srng;
        Ok(Set { epoch: e, n, bitmap: b as u16, data_len: l, data })
    }
}

/// Encode a whole stream as one chunk from a reset state, the run flushed
/// at the end and after every `batch` sets (0 = one batch). Returns the
/// bytes and the batch ends (byte offsets after each batch but the last).
pub fn encode_stream(sets: &[Set], batch: usize) -> Result<(Vec<u8>, Vec<usize>), EncError> {
    let mut e = Encoder::new();
    let mut out = Vec::new();
    let mut cuts = Vec::new();
    for (i, s) in sets.iter().enumerate() {
        e.push(s.epoch, s.n, s.bitmap, s.data_len, &s.data, &mut out)?;
        if batch > 0 && (i + 1) % batch == 0 && i + 1 < sets.len() {
            e.flush(&mut out);
            cuts.push(out.len());
        }
    }
    e.flush(&mut out);
    Ok((out, cuts))
}

/// SHA-256 of the canonical serialisation of `sets` (the vectors' SHA256).
pub fn canon_sha256(sets: &[Set]) -> [u8; 32] {
    use sha2::{Digest, Sha256};
    let mut h = Sha256::new();
    let mut b = Vec::new();
    for s in sets {
        b.clear();
        s.canonical(&mut b);
        h.update(&b);
    }
    h.finalize().into()
}

/// One golden vector of `tests/golden/splr_v1_vectors.txt`.
#[derive(Clone, Debug, Default)]
pub struct Vector {
    pub name: String,
    pub count: usize,
    pub sha256: String,
    pub sets: Vec<Set>,
    pub encoded: Vec<u8>,
    /// sets per batch (A.3), 0 = one batch
    pub batch: usize,
    /// A.3: the single-batch form of the same sets
    pub single_batch: Option<Vec<u8>>,
}

fn unhex(s: &str) -> Option<Vec<u8>> {
    if s == "-" {
        return Some(Vec::new());
    }
    if s.len() % 2 != 0 {
        return None;
    }
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(s.get(i..i + 2)?, 16).ok()).collect()
}

/// Parse a vector file (SEY-3 format plus `BATCH k` and `SINGLE_BATCH hex`).
pub fn parse_vectors(text: &str) -> Result<Vec<Vector>, String> {
    let mut out = Vec::new();
    let mut cur: Option<Vector> = None;
    for (ln, line) in text.lines().enumerate() {
        let bad = |what: &str| format!("line {}: {what}", ln + 1);
        if let Some(name) = line.strip_prefix("VECTOR ") {
            cur = Some(Vector { name: name.to_string(), ..Default::default() });
            continue;
        }
        let Some(v) = cur.as_mut() else { continue };
        if let Some(x) = line.strip_prefix("SETS ") {
            v.count = x.parse().map_err(|_| bad("SETS"))?;
        } else if let Some(x) = line.strip_prefix("SHA256 ") {
            v.sha256 = x.to_string();
        } else if let Some(x) = line.strip_prefix("BATCH ") {
            v.batch = x.parse().map_err(|_| bad("BATCH"))?;
        } else if let Some(x) = line.strip_prefix("SET ") {
            let w: Vec<&str> = x.split_whitespace().collect();
            if w.len() != 5 {
                return Err(bad("SET fields"));
            }
            v.sets.push(Set {
                epoch: w[0].parse().map_err(|_| bad("epoch"))?,
                n: w[1].parse().map_err(|_| bad("n"))?,
                bitmap: u16::from_str_radix(w[2], 16).map_err(|_| bad("bitmap"))?,
                data_len: w[3].parse().map_err(|_| bad("data_len"))?,
                data: unhex(w[4]).ok_or_else(|| bad("data hex"))?,
            });
        } else if let Some(x) = line.strip_prefix("ENCODED ") {
            v.encoded = unhex(x).ok_or_else(|| bad("ENCODED hex"))?;
        } else if let Some(x) = line.strip_prefix("SINGLE_BATCH ") {
            v.single_batch = Some(unhex(x).ok_or_else(|| bad("SINGLE_BATCH hex"))?);
        } else if line == "END" {
            out.push(cur.take().ok_or_else(|| bad("END"))?);
        }
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rec(keys: u16, rng: u32, host: bool) -> Vec<u8> {
        let mut r = vec![0u8; 32];
        r[6] = 3;
        r[8] = keys as u8;
        r[9] = (keys >> 8) as u8;
        r[10] = 9;
        r[11] = if host { 0xFF } else { 0 };
        r[12..16].copy_from_slice(&rng.to_le_bytes());
        r
    }

    #[test]
    fn varint_rules() {
        let ok = |b: &[u8], bits| Rd { b, p: 0 }.varint(bits);
        assert_eq!(ok(&[0x00], 32), Ok(0));
        assert_eq!(ok(&[0xFF, 0xFF, 0xFF, 0xFF, 0x0F], 32), Ok(u32::MAX as u64));
        assert_eq!(ok(&[0xFF, 0xFF, 0xFF, 0xFF, 0x10], 32), Err(DecError::Varint));
        assert_eq!(ok(&[0x80, 0x80, 0x80, 0x80, 0x80, 0x01], 32), Err(DecError::Varint));
        assert_eq!(ok(&[0x80, 0x00], 32), Err(DecError::Varint), "not minimal");
        let mut m = vec![0xFFu8; 9];
        m.push(0x01);
        assert_eq!(ok(&m, 64), Ok(u64::MAX));
        m[9] = 0x02;
        assert_eq!(ok(&m, 64), Err(DecError::Varint));
        assert_eq!(ok(&[0x80], 32), Err(DecError::Truncated));
    }

    #[test]
    fn rng_steps_and_escape() {
        let a = 0x1234_5678;
        let mut x = a;
        for _ in 0..253 {
            x = lcg(x);
        }
        assert_eq!(steps(a, x), Some(253));
        assert_eq!(steps(a, lcg(x)), None);
        assert_eq!(steps(a, a), Some(0));
    }

    #[test]
    fn strict_forms_are_refused() {
        let sets: Vec<Set> =
            (0..3).map(|n| Set { epoch: 1, n, bitmap: 3, data_len: 32, data: [rec(0, 7, true), rec(0, 7, false)].concat() }).collect();
        let (enc, _) = encode_stream(&sets, 0).unwrap();
        let mut d = Decoder::new();
        let mut out = Vec::new();
        d.decode(&enc, 3, &mut out).unwrap();
        assert_eq!(out, sets);
        let dec = |b: &[u8], c: usize| Decoder::new().decode(b, c, &mut Vec::new());
        assert_eq!(dec(&enc, 2), Err(DecError::RunArgs), "a run longer than the record");
        assert_eq!(dec(&enc, 4), Err(DecError::Truncated));
        assert_eq!(dec(&[enc.clone(), vec![0]].concat(), 3), Err(DecError::LeftOver));
        assert_eq!(dec(&[0x20, 0, 1], 1), Err(DecError::Run), "a run never starts a chunk");
        assert_eq!(dec(&[0x03, 1, 0, 0], 1), Err(DecError::ChunkStart));
        assert_eq!(dec(&[0x47, 1, 0, 0, 0], 1), Err(DecError::Flags));
        assert_eq!(dec(&[0x07, 1, 0, 0, 0x8d, 0x04], 1), Err(DecError::Size), "data_len 525");
        assert_eq!(dec(&[0x07, 1, 0, 0x03, 0x80, 0x02, 0], 1), Err(DecError::Size), "2 x 256");
        assert_eq!(dec(&[0x17, 1, 0, 0, 32, 1], 1), Err(DecError::RngFlag), "bitmap 0: no RNG mode");
        assert_eq!(dec(&[0x17, 1, 0, 1, 32, 0, 0], 1), Err(DecError::K));
        assert_eq!(dec(&[0x17, 1, 0, 1, 32, 255, 0], 1), Err(DecError::K));
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x02], 1), Err(DecError::SeatMask), "one seat, mask bit 1");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x01, 0x10, 9], 1), Err(DecError::ChangeMask), "byte 4 of a 4-byte record");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x01, 0x00], 1), Err(DecError::ChangeMask), "empty change mask");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x08, 1], 2), Err(DecError::Dn));
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x01, 1, 5, 0x00], 2), Err(DecError::Epoch));
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x01, 2, 0, 0x00], 2).map(|_| ()), Ok(()), "E with a new epoch");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x20, 1, 1], 2), Err(DecError::RunArgs), "k > 0 outside RNG mode");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x20, 0, 0], 2), Err(DecError::RunArgs), "m = 0");
        assert_eq!(dec(&[0x07, 1, 0, 1, 4, 0x00, 0x21, 0, 1], 2), Err(DecError::Run));
        assert_eq!(dec(&[], 0), Err(DecError::Count));
        assert_eq!(dec(&[], 601), Err(DecError::Count));
        // the encoder refuses what the format cannot carry
        let mut e = Encoder::new();
        let mut o = Vec::new();
        assert_eq!(e.push(1, 0, 0x100, 1, &[0], &mut o), Err(EncError::Bitmap));
        assert_eq!(e.push(1, 0, 3, 255, &[0; 510], &mut o), Err(EncError::Size));
        assert_eq!(e.push(1, 0, 3, 2, &[0; 3], &mut o), Err(EncError::DataLen));
        e.push(1, 5, 1, 2, &[0; 2], &mut o).unwrap();
        let k = o.len();
        assert_eq!(e.push(1, 5, 1, 2, &[0; 2], &mut o), Err(EncError::Repeat));
        assert_eq!(o.len(), k);
        o.clear();
        assert!(o.is_empty());
    }

    #[test]
    fn run_split_anywhere_decodes_to_the_same_sets() {
        // a decoder accepts runs split at any point (§7.3), across records of one chunk
        let sets: Vec<Set> =
            (0..20).map(|n| Set { epoch: 1, n, bitmap: 1, data_len: 32, data: rec(0, 5, true) }).collect();
        for b in [1, 2, 3, 7, 19] {
            let mut e = Encoder::new();
            let mut d = Decoder::new();
            let mut got = Vec::new();
            for part in sets.chunks(b) {
                let mut o = Vec::new();
                for s in part {
                    e.push(s.epoch, s.n, s.bitmap, s.data_len, &s.data, &mut o).unwrap();
                }
                e.flush(&mut o);
                d.decode(&o, part.len(), &mut got).unwrap();
            }
            assert_eq!(got, sets, "batch {b}");
        }
    }
}
