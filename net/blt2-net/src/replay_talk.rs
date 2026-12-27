//! 3.6 G-ONE-CIKAN (`docs/v36/G-ONE-CIKAN-1.md`): the server replay's voice activity markers, a sidecar file
//! `<match_id>.b5t` next to the match's `.b5r` (the device recordings carry the same markers as TALK chunks).
//!
//! Only who and when: from set `n` of the session on (until the next entry) the seats in `mask` (bit = DS aid, the
//! karne's seat) were heard talking on the server's voice hub (`voice::hub::VoiceHub::take_talk`, mapped from lobby
//! slots to aids by the relay). No audio, no level, no name. The `.b5r` is never touched: a server without voice, a
//! match nobody talked in, or an older server writes no `.b5t`, and the `.b5r` is byte for byte the file it always was.
//! The tools (`tools/b5r_highlights.py`) read it beside a downloaded or local `.b5r`; the download path is part 2.
//!
//! Layout v1 (little-endian):
//!
//! | bytes | field |
//! |-------|-------|
//! | 16    | head: magic `BLT2STLK`, version u16 (1), 0 u16, ds_epoch u32 (the session of every entry) |
//! | 32    | match id (the `.b5r`'s id) |
//! | 4     | count u32 (1..=[`ENTRIES_MAX`]) |
//! | 5 x count | entry: n u32, mask u8 (n non-decreasing) |
//! | 32    | SHA-256 of every byte before this field |
//!
//! The reader ([`parse`]) is strict: magic, version, the match id it is asked for, the count against the length, the
//! order and the hash.

use sha2::{Digest, Sha256};

pub const MAGIC: &[u8; 8] = b"BLT2STLK";
pub const VERSION: u16 = 1;
pub const SUFFIX: &str = ".b5t";
/// entries of one match (one per change of the talking set; a long evening of lively talk has a few thousand)
pub const ENTRIES_MAX: usize = 16_384;
pub const HEAD: usize = 16 + 32 + 4;
pub const ENTRY: usize = 5;
pub const TAIL: usize = 32;

/// The file's bytes for match `id` (session `ds_epoch`). None when there is nothing to write (no entry) or too much.
pub fn encode(id: &[u8; 32], ds_epoch: u32, entries: &[(u32, u8)]) -> Option<Vec<u8>> {
    if entries.is_empty() || entries.len() > ENTRIES_MAX || entries.windows(2).any(|w| w[1].0 < w[0].0) {
        return None;
    }
    let mut b = Vec::with_capacity(HEAD + ENTRY * entries.len() + TAIL);
    b.extend_from_slice(MAGIC);
    b.extend_from_slice(&VERSION.to_le_bytes());
    b.extend_from_slice(&0u16.to_le_bytes());
    b.extend_from_slice(&ds_epoch.to_le_bytes());
    b.extend_from_slice(id);
    b.extend_from_slice(&(entries.len() as u32).to_le_bytes());
    for (n, m) in entries {
        b.extend_from_slice(&n.to_le_bytes());
        b.push(*m);
    }
    let h: [u8; 32] = Sha256::digest(&b).into();
    b.extend_from_slice(&h);
    Some(b)
}

/// (ds_epoch, entries) of a `.b5t` of match `id`; None for anything else.
pub fn parse(b: &[u8], id: &[u8; 32]) -> Option<(u32, Vec<(u32, u8)>)> {
    if b.len() < HEAD + ENTRY + TAIL || &b[..8] != MAGIC {
        return None;
    }
    let u16_at = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]);
    let u32_at = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    if u16_at(8) != VERSION || u16_at(10) != 0 || &b[16..48] != id {
        return None;
    }
    let ds_epoch = u32_at(12);
    let count = u32_at(48) as usize;
    if count == 0 || count > ENTRIES_MAX || b.len() != HEAD + ENTRY * count + TAIL {
        return None;
    }
    let body = b.len() - TAIL;
    let h: [u8; 32] = Sha256::digest(&b[..body]).into();
    if h[..] != b[body..] {
        return None;
    }
    let mut v = Vec::with_capacity(count);
    for i in 0..count {
        let o = HEAD + ENTRY * i;
        let e = (u32_at(o), b[o + 4]);
        if v.last().is_some_and(|l: &(u32, u8)| e.0 < l.0) {
            return None;
        }
        v.push(e);
    }
    Some((ds_epoch, v))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trip_and_strict_reader() {
        let id = [7u8; 32];
        let e = vec![(10, 0b01), (10, 0b11), (250, 0b10), (900, 0)];
        let b = encode(&id, 3, &e).unwrap();
        assert_eq!(b.len(), HEAD + ENTRY * 4 + TAIL);
        assert_eq!(parse(&b, &id), Some((3, e.clone())));
        assert_eq!(parse(&b, &[8u8; 32]), None); // another match
        let mut bad = b.clone();
        bad[HEAD + 4] ^= 1; // a mask changed: the hash fails
        assert_eq!(parse(&bad, &id), None);
        assert_eq!(parse(&b[..b.len() - 1], &id), None);
        assert!(encode(&id, 3, &[]).is_none());
        assert!(encode(&id, 3, &[(5, 1), (4, 0)]).is_none()); // keys never go back
        assert!(encode(&id, 3, &vec![(1, 1); ENTRIES_MAX + 1]).is_none());
    }
}
