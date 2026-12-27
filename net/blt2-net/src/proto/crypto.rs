//! Tickets, HKDF key derivation and the lanes' AEAD (B2W/3, SEC-3).
//!
//! A ticket is issued by the server (lobby) and handed to the runner out of
//! band (launcher -> env `NDS_WMNET_TICKET`). It has a public 16-byte id that
//! travels in HELLO and a 32-byte secret that crosses the network only inside
//! the encrypted lobby channel (B2L/3, SEC-2; before 3.5 the lobby was clear).
//!
//! ```text
//! PRK   = HKDF-Extract(salt = "B2W/3 ticket", IKM = secret)
//! k_c2s = HKDF-Expand(PRK, "B2W/3 c2s" | ticket_id | session_id_le64, 32)
//! k_s2c = HKDF-Expand(PRK, "B2W/3 s2c" | ticket_id | session_id_le64, 32)
//! nonce = u32le(seq) | session_id_le64[0..7] | dir      (dir 0x01 c2s, 0x02 s2c)
//! datagram = clear part (AAD) | ChaCha20-Poly1305(k_dir, nonce, AAD, rest) | tag[16]
//! ```
//! The clear part is the 36-byte header, plus for a HELLO the first 20 body
//! bytes (proto, flags, ticket_id: the relay needs the ticket id to find the
//! key). Everything else (records, the HELLO's MAC, build, ROM hash and
//! clock) is encrypted. Keys are per ticket, session and direction; the seq
//! is unique per key (a sender never wraps it: [`SEQ_LAST`] ends the session),
//! so a (key, nonce) pair is never used twice. The same [`LaneKey`] seals the
//! voice lane (B2V/2, `crate::voice`), whose header has session and seq at
//! the same offsets.

use chacha20poly1305::aead::{AeadInPlace, KeyInit as AeadKeyInit};
use chacha20poly1305::{ChaCha20Poly1305, Key, Nonce, Tag};
use hkdf::Hkdf;
use hmac::{Hmac, KeyInit, Mac};
use sha2::Sha256;

use crate::util::{hex, os_random, unhex};

type HmacSha256 = Hmac<Sha256>;

pub const HKDF_SALT: &[u8] = b"B2W/3 ticket";
pub const INFO_C2S: &[u8] = b"B2W/3 c2s";
pub const INFO_S2C: &[u8] = b"B2W/3 s2c";

/// AEAD tag length (Poly1305).
pub const AEAD_TAG_LEN: usize = 16;
/// Nonce direction byte: client (runner, spectator, voice client) -> server.
pub const DIR_C2S: u8 = 0x01;
/// Nonce direction byte: server (relay, voice hub) -> client.
pub const DIR_S2C: u8 = 0x02;
/// The last datagram seq a sender may use under one key. A link whose next
/// seq would pass it sends nothing more (the session ends by silence and a
/// new HELLO makes new keys), so a nonce never repeats.
pub const SEQ_LAST: u32 = u32::MAX;
/// Byte offsets of session_id (u64 LE) and seq (u32 LE) in a B2W and a B2V
/// datagram (both headers put them at 4 and 12).
pub const OFF_SESSION: usize = 4;
pub const OFF_SEQ: usize = 12;

#[derive(Clone, PartialEq, Eq)]
pub struct Ticket {
    pub id: [u8; 16],
    pub secret: [u8; 32],
}

impl std::fmt::Debug for Ticket {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        // never print the secret
        write!(f, "Ticket({})", hex(&self.id))
    }
}

impl Ticket {
    /// Fresh random ticket (OS CSPRNG).
    pub fn random() -> Self {
        let mut id = [0u8; 16];
        let mut secret = [0u8; 32];
        os_random(&mut id);
        os_random(&mut secret);
        Ticket { id, secret }
    }

    /// Deterministic development ticket for `--dev-room`: derived from a
    /// shared dev secret, room name and slot. The server accepts these only
    /// from loopback/private source addresses.
    pub fn dev(dev_secret: &[u8], room: &str, slot: u8) -> Self {
        let mut m = HmacSha256::new_from_slice(dev_secret).expect("hmac key");
        m.update(b"B2W/2 dev id");
        m.update(room.as_bytes());
        m.update(&[0, slot]);
        let idfull = m.finalize().into_bytes();
        let mut id = [0u8; 16];
        id.copy_from_slice(&idfull[..16]);
        let mut m = HmacSha256::new_from_slice(dev_secret).expect("hmac key");
        m.update(b"B2W/2 dev secret");
        m.update(&id);
        let s = m.finalize().into_bytes();
        let mut secret = [0u8; 32];
        secret.copy_from_slice(&s[..32]);
        Ticket { id, secret }
    }

    /// Text form for env vars / JSON: `b2t1.<32 hex id>.<64 hex secret>`.
    pub fn encode(&self) -> String {
        format!("b2t1.{}.{}", hex(&self.id), hex(&self.secret))
    }

    pub fn parse(s: &str) -> Option<Ticket> {
        let mut it = s.trim().split('.');
        if it.next()? != "b2t1" {
            return None;
        }
        let id = unhex(it.next()?)?;
        let secret = unhex(it.next()?)?;
        if it.next().is_some() || id.len() != 16 || secret.len() != 32 {
            return None;
        }
        let mut t = Ticket {
            id: [0; 16],
            secret: [0; 32],
        };
        t.id.copy_from_slice(&id);
        t.secret.copy_from_slice(&secret);
        Some(t)
    }

    /// Raw directional keys for a session: (client->server, server->client).
    pub fn derive_raw(&self, session_id: u64) -> ([u8; 32], [u8; 32]) {
        let hk = Hkdf::<Sha256>::new(Some(HKDF_SALT), &self.secret);
        let mut c2s = [0u8; 32];
        let mut s2c = [0u8; 32];
        let mut info = Vec::with_capacity(48);
        info.extend_from_slice(INFO_C2S);
        info.extend_from_slice(&self.id);
        info.extend_from_slice(&session_id.to_le_bytes());
        hk.expand(&info, &mut c2s).expect("hkdf len");
        info.clear();
        info.extend_from_slice(INFO_S2C);
        info.extend_from_slice(&self.id);
        info.extend_from_slice(&session_id.to_le_bytes());
        hk.expand(&info, &mut s2c).expect("hkdf len");
        (c2s, s2c)
    }

    pub fn session_keys(&self, session_id: u64) -> SessionKeys {
        let (c2s, s2c) = self.derive_raw(session_id);
        SessionKeys {
            c2s: LaneKey::new(&c2s, DIR_C2S),
            s2c: LaneKey::new(&s2c, DIR_S2C),
        }
    }
}

/// One direction of a lane session: a ChaCha20-Poly1305 (IETF, RFC 8439)
/// key plus the nonce's direction byte.
#[derive(Clone)]
pub struct LaneKey {
    aead: ChaCha20Poly1305,
    dir: u8,
}

/// nonce = u32le(seq) | session_id_le64[0..7] | dir.
pub fn lane_nonce(dir: u8, session_id: u64, seq: u32) -> [u8; 12] {
    let mut n = [0u8; 12];
    n[0..4].copy_from_slice(&seq.to_le_bytes());
    n[4..11].copy_from_slice(&session_id.to_le_bytes()[0..7]);
    n[11] = dir;
    n
}

impl LaneKey {
    pub fn new(key: &[u8; 32], dir: u8) -> Self {
        LaneKey { aead: <ChaCha20Poly1305 as AeadKeyInit>::new(Key::from_slice(key)), dir }
    }

    pub fn dir(&self) -> u8 {
        self.dir
    }

    /// Seal `buf` in place: `buf[..clear]` is the AAD, `buf[clear..]` is
    /// encrypted, the 16-byte tag is appended.
    pub fn seal(&self, session_id: u64, seq: u32, buf: &mut Vec<u8>, clear: usize) {
        let clear = clear.min(buf.len());
        let (ad, text) = buf.split_at_mut(clear);
        let tag = self
            .aead
            .encrypt_in_place_detached(Nonce::from_slice(&lane_nonce(self.dir, session_id, seq)), ad, text)
            .expect("aead length");
        buf.extend_from_slice(&tag);
    }

    /// Open a sealed datagram `d` (clear | ciphertext | tag): on success a copy
    /// of the same length with the ciphertext replaced by the plaintext (the
    /// tag bytes stay at the end, so the lanes' `payload_of`/`body` slicing is
    /// unchanged). None when the tag does not verify (nothing is decrypted).
    pub fn open(&self, session_id: u64, seq: u32, d: &[u8], clear: usize) -> Option<Vec<u8>> {
        if d.len() < clear + AEAD_TAG_LEN {
            return None;
        }
        let n = d.len() - AEAD_TAG_LEN;
        let mut out = d.to_vec();
        let (body, tag) = out.split_at_mut(n);
        let (ad, text) = body.split_at_mut(clear);
        self.aead
            .decrypt_in_place_detached(
                Nonce::from_slice(&lane_nonce(self.dir, session_id, seq)),
                ad,
                text,
                Tag::from_slice(tag),
            )
            .ok()?;
        Some(out)
    }

    /// Seal a B2W datagram built as header | payload (no tag yet): session and
    /// seq are read from the header; the clear part is the header (plus the
    /// HELLO's first [`super::wire::HELLO_CLEAR`] body bytes for a HELLO).
    pub fn seal_datagram(&self, buf: &mut Vec<u8>) {
        let (sid, seq) = dgram_ids(buf);
        if seq == 0 {
            // a used-up link (Link::exhausted) never seals: an empty datagram
            // is dropped by every receiver, a repeated nonce would not be
            buf.clear();
            return;
        }
        let clear = super::wire::clear_len(buf);
        self.seal(sid, seq, buf, clear);
    }

    /// Open a whole B2W datagram (header | sealed payload | tag); see [`Self::open`].
    pub fn open_datagram(&self, d: &[u8]) -> Option<Vec<u8>> {
        if d.len() < super::wire::HEADER_LEN + AEAD_TAG_LEN {
            return None;
        }
        let (sid, seq) = dgram_ids(d);
        self.open(sid, seq, d, super::wire::clear_len(d))
    }
}

/// (session_id, seq) at the fixed offsets of a B2W / B2V header (`d` is at
/// least 16 bytes long; shorter gives zeros, which no sender uses).
pub fn dgram_ids(d: &[u8]) -> (u64, u32) {
    if d.len() < OFF_SEQ + 4 {
        return (0, 0);
    }
    let sid = u64::from_le_bytes(d[OFF_SESSION..OFF_SESSION + 8].try_into().unwrap());
    let seq = u32::from_le_bytes(d[OFF_SEQ..OFF_SEQ + 4].try_into().unwrap());
    (sid, seq)
}

#[derive(Clone)]
pub struct SessionKeys {
    pub c2s: LaneKey,
    pub s2c: LaneKey,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hkdf_rfc5869_case1_sanity() {
        // RFC 5869 test case 1, to make sure the crate wiring is HKDF-SHA256.
        let ikm = [0x0bu8; 22];
        let salt = unhex("000102030405060708090a0b0c").unwrap();
        let info = unhex("f0f1f2f3f4f5f6f7f8f9").unwrap();
        let hk = Hkdf::<Sha256>::new(Some(&salt), &ikm);
        let mut okm = [0u8; 42];
        hk.expand(&info, &mut okm).unwrap();
        assert_eq!(
            hex(&okm),
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"
        );
    }

    #[test]
    fn hmac_rfc4231_case2_sanity() {
        let mut m = HmacSha256::new_from_slice(b"Jefe").unwrap();
        m.update(b"what do ya want for nothing?");
        assert_eq!(
            hex(&m.finalize().into_bytes()),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"
        );
    }

    #[test]
    fn ticket_text_roundtrip() {
        let t = Ticket::random();
        let s = t.encode();
        assert_eq!(Ticket::parse(&s), Some(t));
        assert!(Ticket::parse("b2t1.00.11").is_none());
    }

    #[test]
    fn aead_rfc8439_sanity() {
        // RFC 8439 §2.8.2 (AEAD_CHACHA20_POLY1305 test vector), through the crate.
        let key: [u8; 32] = unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f").unwrap().try_into().unwrap();
        let nonce = unhex("070000004041424344454647").unwrap();
        let ad = unhex("50515253c0c1c2c3c4c5c6c7").unwrap();
        let mut text = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.".to_vec();
        let c = <ChaCha20Poly1305 as AeadKeyInit>::new(Key::from_slice(&key));
        let tag = c.encrypt_in_place_detached(Nonce::from_slice(&nonce), &ad, &mut text).unwrap();
        assert_eq!(hex(&tag), "1ae10b594f09e26a7e902ecbd0600691");
        assert_eq!(&hex(&text)[..32], "d31a8d34648e60db7b86afbc53ef7ec2");
    }

    #[test]
    fn lane_seal_open() {
        let k = LaneKey::new(&[7u8; 32], DIR_C2S);
        let mut d = b"0123456789abcdef-header-and-a-secret-payload".to_vec();
        let plain = d.clone();
        k.seal(0x1122334455667788, 5, &mut d, 16);
        assert_eq!(d.len(), plain.len() + AEAD_TAG_LEN);
        assert_eq!(&d[..16], &plain[..16]);
        assert_ne!(&d[16..plain.len()], &plain[16..]);
        let o = k.open(0x1122334455667788, 5, &d, 16).unwrap();
        assert_eq!(&o[..plain.len()], &plain[..]);
        // any flipped bit, another seq, session or direction: refused
        for i in 0..d.len() {
            let mut bad = d.clone();
            bad[i] ^= 1;
            assert!(k.open(0x1122334455667788, 5, &bad, 16).is_none(), "byte {i}");
        }
        assert!(k.open(0x1122334455667788, 6, &d, 16).is_none());
        assert!(k.open(0x1122334455667789, 5, &d, 16).is_none());
        assert!(LaneKey::new(&[7u8; 32], DIR_S2C).open(0x1122334455667788, 5, &d, 16).is_none());
        assert!(k.open(0x1122334455667788, 5, &d[..20], 16).is_none());
    }
}
