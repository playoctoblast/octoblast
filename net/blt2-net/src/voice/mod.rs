//! V3-VOICE (PLAN §8.1 rulings 54 and 60, ACIK_ISLER V3-VOICE): the voice
//! wire B2V/1, its keys, the server-side hub ([`hub::VoiceHub`], sans-IO)
//! and a reference client ([`client::VoiceClient`], tests and load runs).
//!
//! Voice is a stream of its own next to B2W/3: it never touches the game's
//! datagrams, lockstep or the network identity. It travels on the room
//! server's UDP port (the relay port: no extra port to forward for a
//! direct-IP host), told apart by its magic (`B2 56`; B2W/3 is `B2 57`,
//! discovery is ASCII). The relay thread only hands voice datagrams to the
//! voice thread through a bounded queue (dropped when full, never waited
//! for); all voice work runs on that thread (`server.rs`).
//!
//! The server only forwards: no mixing, no recording, no storage. A frame
//! is forwarded to every other member of the room that has a live voice
//! session (room-wide channel, ruling 60 default) and then forgotten.
//!
//! ```text
//! datagram   magic B2 56 | version 2 | kind u8 | session_id u64 | seq u32 | sealed body | tag[16]
//! keys       PRK   = HKDF-Extract(salt = "B2V/2 voice", IKM = the seat's voice_key (ASCII hex))
//!            k_c2s = HKDF-Expand(PRK, "B2V/2 c2s" | u8 len | room_id | u8 slot | u64le session_id, 32)
//!            k_s2c = HKDF-Expand(PRK, "B2V/2 s2c" | u8 len | room_id | u8 slot | u64le session_id, 32)
//! seal       ChaCha20-Poly1305(k_dir, nonce = u32le(seq) | session_id_le64[0..7] | dir, AAD = clear part)
//!            clear part = the 16-byte header; for a HELLO the whole datagram (room id, slot and clock only:
//!            the hub needs them to find the key; nothing in a HELLO is personal)
//! ```
//! SEC-3 (3.5, SEC1-02): B2V/1 sent the Opus frames in clear under an 8-byte
//! HMAC whose key came from the room-lifetime `player_token`. The voice key
//! is now a separate per-seat, per-match secret (32 random bytes, made by the
//! lobby when the seat is taken and again when a match ends), delivered only
//! inside the encrypted lobby (B2L/3) in the seat's own answers, so only a
//! seated real player can open a voice session for its own seat; a virtual
//! (party) player has no key and no voice (one microphone per device). The
//! hub opens each frame and seals it again for every listener under that
//! listener's own key.
//! Kinds and bodies: [`kind`], `docs/V3_VOICE.md` §2.

pub mod client;
pub mod hub;

use hkdf::Hkdf;
use sha2::Sha256;

use crate::proto::crypto::{LaneKey, AEAD_TAG_LEN, DIR_C2S, DIR_S2C};

pub const MAGIC: [u8; 2] = [0xB2, 0x56];
pub const VERSION: u8 = 2;
pub const PROTO: u16 = 2;
pub const HDR_LEN: usize = 16;
pub const TAG_LEN: usize = AEAD_TAG_LEN;
/// Smallest valid datagram: header + tag.
pub const MIN_DGRAM: usize = HDR_LEN + TAG_LEN;
/// Largest datagram either side sends or accepts.
pub const MAX_DGRAM: usize = 640;
/// Largest Opus payload in one frame (24 kbps x 20 ms is ~60 bytes; 400
/// leaves room for a 120 kbps burst and keeps the datagram under 1200).
pub const MAX_OPUS: usize = 400;
pub const MAX_ROOM_ID: usize = 32;
/// One voice frame (Opus, 48 kHz mono).
pub const FRAME_MS: u8 = 20;

pub const HKDF_SALT: &[u8] = b"B2V/2 voice";
pub const INFO_C2S: &[u8] = b"B2V/2 c2s";
pub const INFO_S2C: &[u8] = b"B2V/2 s2c";

pub mod kind {
    /// c2s: room_id_len u8, room_id, slot u8, flags u8 (0), client_time_ms u64, proto u16, rsv u16
    pub const HELLO: u8 = 1;
    /// s2c: proto u16, frame_ms u8, max_speakers u8, member_kbps u16, members u8 (bitmap of live voice
    /// sessions by slot), rsv u8, room_kbps u32
    pub const WELCOME: u8 = 2;
    /// s2c (authenticated HELLO only): reason u8, rsv[3]
    pub const REJECT: u8 = 3;
    /// c2s: frame_seq u32, flags u8, level u8, opus_len u16, t_send_us u32, opus[opus_len]
    pub const FRAME: u8 = 4;
    /// s2c: from_slot u8, rsv u8, then the FRAME body as the speaker sent it
    pub const FRAME_FWD: u8 = 5;
    /// c2s keepalive: nonce u32, flags u8 (bit 0 talking), rsv[3]
    pub const PING: u8 = 6;
    /// s2c: nonce u32, members u8, talking u8 (bitmap of members heard in the last 400 ms), rsv[2]
    pub const PONG: u8 = 7;
    /// either way: reason u8, rsv[3]
    pub const BYE: u8 = 8;
}

pub mod frame_flag {
    /// first frame of a talk spurt (the receiver resets its jitter buffer)
    pub const START: u8 = 0x01;
    /// the talk spurt ended (push-to-talk released); no audio (opus_len 0)
    pub const END: u8 = 0x02;
    pub const ALL: u8 = START | END;
}

pub mod reject {
    pub const PROTO: u8 = 1;
    pub const STALE: u8 = 2;
    pub const FULL: u8 = 3;
}

pub mod bye {
    pub const QUIT: u8 = 0;
    pub const REPLACED: u8 = 1;
    pub const REMOVED: u8 = 2;
    pub const TIMEOUT: u8 = 3;
}

/// Cheap demux test used by the relay thread (one compare per datagram).
#[inline]
pub fn is_voice(d: &[u8]) -> bool {
    d.len() >= 2 && d[0] == MAGIC[0] && d[1] == MAGIC[1]
}

/// The per-seat voice key of a room member (lobby `voice_key`) -> directional
/// keys of one voice session. Raw keys, for golden vectors and the C++ mirror.
pub fn derive_raw(token: &str, room_id: &str, slot: u8, session_id: u64) -> ([u8; 32], [u8; 32]) {
    let hk = Hkdf::<Sha256>::new(Some(HKDF_SALT), token.as_bytes());
    let mut info = Vec::with_capacity(16 + room_id.len() + 10);
    let mut out = [[0u8; 32]; 2];
    for (i, label) in [INFO_C2S, INFO_S2C].iter().enumerate() {
        info.clear();
        info.extend_from_slice(label);
        info.push(room_id.len().min(255) as u8);
        info.extend_from_slice(room_id.as_bytes());
        info.push(slot);
        info.extend_from_slice(&session_id.to_le_bytes());
        hk.expand(&info, &mut out[i]).expect("hkdf len");
    }
    (out[0], out[1])
}

#[derive(Clone)]
pub struct Keys {
    pub c2s: LaneKey,
    pub s2c: LaneKey,
}

pub fn keys(token: &str, room_id: &str, slot: u8, session_id: u64) -> Keys {
    let (c, s) = derive_raw(token, room_id, slot, session_id);
    Keys { c2s: LaneKey::new(&c, DIR_C2S), s2c: LaneKey::new(&s, DIR_S2C) }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Header {
    pub kind: u8,
    pub session_id: u64,
    pub seq: u32,
}

/// Structural check of a datagram: magic, version, size bounds, kind range,
/// non-zero session and seq. Does not look at the tag.
pub fn parse_header(d: &[u8]) -> Option<Header> {
    if d.len() < MIN_DGRAM || d.len() > MAX_DGRAM || !is_voice(d) || d[2] != VERSION {
        return None;
    }
    let kind = d[3];
    if !(kind::HELLO..=kind::BYE).contains(&kind) {
        return None;
    }
    let session_id = u64::from_le_bytes(d[4..12].try_into().ok()?);
    let seq = u32::from_le_bytes(d[12..16].try_into().ok()?);
    if session_id == 0 || seq == 0 {
        return None;
    }
    Some(Header { kind, session_id, seq })
}

/// The body between the header and the tag.
pub fn body(d: &[u8]) -> &[u8] {
    &d[HDR_LEN..d.len() - TAG_LEN]
}

/// The clear (AAD) part of a voice datagram of `kind_` whose header and body
/// are `len` bytes long (without the tag).
pub fn clear_len(kind_: u8, len: usize) -> usize {
    if kind_ == kind::HELLO {
        len
    } else {
        HDR_LEN.min(len)
    }
}

/// Header | sealed body | tag(key).
pub fn seal(kind_: u8, session_id: u64, seq: u32, body: &[u8], key: &LaneKey) -> Vec<u8> {
    let mut d = Vec::with_capacity(HDR_LEN + body.len() + TAG_LEN);
    d.extend_from_slice(&MAGIC);
    d.push(VERSION);
    d.push(kind_);
    d.extend_from_slice(&session_id.to_le_bytes());
    d.extend_from_slice(&seq.to_le_bytes());
    d.extend_from_slice(body);
    let clear = clear_len(kind_, d.len());
    key.seal(session_id, seq, &mut d, clear);
    d
}

/// Open a datagram whose header passed [`parse_header`]: the same bytes with
/// the body decrypted (the tag stays at the end, so [`body`] works on it), or
/// None when the tag does not verify.
pub fn open(d: &[u8], key: &LaneKey) -> Option<Vec<u8>> {
    let h = parse_header(d)?;
    key.open(h.session_id, h.seq, d, clear_len(h.kind, d.len() - TAG_LEN))
}

/// True when `d` verifies under `key` (tests; receivers use [`open`]).
pub fn verify(d: &[u8], key: &LaneKey) -> bool {
    open(d, key).is_some()
}

// ------------------------------------------------------------------ bodies

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hello {
    pub room_id: String,
    pub slot: u8,
    pub client_time_ms: u64,
    pub proto: u16,
}

impl Hello {
    pub fn encode(&self) -> Vec<u8> {
        let mut b = Vec::with_capacity(14 + self.room_id.len());
        b.push(self.room_id.len() as u8);
        b.extend_from_slice(self.room_id.as_bytes());
        b.push(self.slot);
        b.push(0);
        b.extend_from_slice(&self.client_time_ms.to_le_bytes());
        b.extend_from_slice(&self.proto.to_le_bytes());
        b.extend_from_slice(&[0, 0]);
        b
    }

    pub fn decode(b: &[u8]) -> Option<Hello> {
        let n = *b.first()? as usize;
        if n == 0 || n > MAX_ROOM_ID || b.len() != 1 + n + 14 {
            return None;
        }
        let room = &b[1..1 + n];
        if !room.iter().all(|c| (0x21..=0x7E).contains(c)) {
            return None;
        }
        let r = &b[1 + n..];
        if r[1] != 0 || r[12] != 0 || r[13] != 0 || r[0] > 7 {
            return None;
        }
        Some(Hello {
            room_id: String::from_utf8(room.to_vec()).ok()?,
            slot: r[0],
            client_time_ms: u64::from_le_bytes(r[2..10].try_into().ok()?),
            proto: u16::from_le_bytes([r[10], r[11]]),
        })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Welcome {
    pub proto: u16,
    pub frame_ms: u8,
    pub max_speakers: u8,
    pub member_kbps: u16,
    pub members: u8,
    pub room_kbps: u32,
}

impl Welcome {
    pub fn encode(&self) -> Vec<u8> {
        let mut b = Vec::with_capacity(12);
        b.extend_from_slice(&self.proto.to_le_bytes());
        b.push(self.frame_ms);
        b.push(self.max_speakers);
        b.extend_from_slice(&self.member_kbps.to_le_bytes());
        b.push(self.members);
        b.push(0);
        b.extend_from_slice(&self.room_kbps.to_le_bytes());
        b
    }

    pub fn decode(b: &[u8]) -> Option<Welcome> {
        if b.len() != 12 || b[7] != 0 {
            return None;
        }
        Some(Welcome {
            proto: u16::from_le_bytes([b[0], b[1]]),
            frame_ms: b[2],
            max_speakers: b[3],
            member_kbps: u16::from_le_bytes([b[4], b[5]]),
            members: b[6],
            room_kbps: u32::from_le_bytes(b[8..12].try_into().ok()?),
        })
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    pub frame_seq: u32,
    pub flags: u8,
    pub level: u8,
    pub t_send_us: u32,
    pub opus: Vec<u8>,
}

impl Frame {
    pub fn encode(&self) -> Vec<u8> {
        let mut b = Vec::with_capacity(12 + self.opus.len());
        self.encode_into(&mut b);
        b
    }

    pub fn encode_into(&self, b: &mut Vec<u8>) {
        b.extend_from_slice(&self.frame_seq.to_le_bytes());
        b.push(self.flags);
        b.push(self.level);
        b.extend_from_slice(&(self.opus.len() as u16).to_le_bytes());
        b.extend_from_slice(&self.t_send_us.to_le_bytes());
        b.extend_from_slice(&self.opus);
    }

    /// A FRAME body (canonical: unknown flags, an END with audio or a length
    /// that does not consume the body exactly are refused).
    pub fn decode(b: &[u8]) -> Option<Frame> {
        if b.len() < 12 {
            return None;
        }
        let flags = b[4];
        let n = u16::from_le_bytes([b[6], b[7]]) as usize;
        if flags & !frame_flag::ALL != 0 || n > MAX_OPUS || b.len() != 12 + n {
            return None;
        }
        if flags & frame_flag::END != 0 && n != 0 {
            return None;
        }
        if flags & frame_flag::END == 0 && n == 0 {
            return None;
        }
        Some(Frame {
            frame_seq: u32::from_le_bytes(b[0..4].try_into().ok()?),
            flags,
            level: b[5],
            t_send_us: u32::from_le_bytes(b[8..12].try_into().ok()?),
            opus: b[12..].to_vec(),
        })
    }
}

/// FRAME_FWD body: from_slot, rsv, FRAME body.
pub fn decode_fwd(b: &[u8]) -> Option<(u8, Frame)> {
    if b.len() < 2 || b[0] > 7 || b[1] != 0 {
        return None;
    }
    Some((b[0], Frame::decode(&b[2..])?))
}

/// PING / PONG / REJECT / BYE share small fixed bodies.
pub fn ping_body(nonce: u32, talking: bool) -> Vec<u8> {
    let mut b = nonce.to_le_bytes().to_vec();
    b.extend_from_slice(&[talking as u8, 0, 0, 0]);
    b
}

pub fn decode_ping(b: &[u8]) -> Option<(u32, bool)> {
    if b.len() != 8 || b[4] > 1 || b[5..8] != [0, 0, 0] {
        return None;
    }
    Some((u32::from_le_bytes(b[0..4].try_into().ok()?), b[4] == 1))
}

pub fn pong_body(nonce: u32, members: u8, talking: u8) -> Vec<u8> {
    let mut b = nonce.to_le_bytes().to_vec();
    b.extend_from_slice(&[members, talking, 0, 0]);
    b
}

pub fn decode_pong(b: &[u8]) -> Option<(u32, u8, u8)> {
    if b.len() != 8 || b[6..8] != [0, 0] {
        return None;
    }
    Some((u32::from_le_bytes(b[0..4].try_into().ok()?), b[4], b[5]))
}

pub fn code_body(code: u8) -> Vec<u8> {
    vec![code, 0, 0, 0]
}

pub fn decode_code(b: &[u8]) -> Option<u8> {
    if b.len() != 4 || b[1..4] != [0, 0, 0] {
        return None;
    }
    Some(b[0])
}

/// 64-wide anti-replay window on a datagram sequence (per direction).
#[derive(Clone, Debug, Default)]
pub struct ReplayWindow {
    top: u32,
    bits: u64,
}

impl ReplayWindow {
    /// Would `seq` be accepted? (no state change)
    pub fn check(&self, seq: u32) -> bool {
        if seq > self.top {
            return true;
        }
        let back = self.top - seq;
        back < 64 && self.bits & (1u64 << back) == 0
    }

    /// Record an accepted `seq`; returns true when it is the newest so far.
    pub fn commit(&mut self, seq: u32) -> bool {
        if seq > self.top {
            let shift = seq - self.top;
            self.bits = if shift >= 64 { 0 } else { self.bits << shift };
            self.bits |= 1;
            self.top = seq;
            true
        } else {
            let back = self.top - seq;
            if back < 64 {
                self.bits |= 1u64 << back;
            }
            false
        }
    }
}

/// Golden vectors shared with the C++ client (`app20/voice/`): keys for a
/// fixed token/room/slot/session and one datagram of every kind.
pub mod vectors {
    use super::*;
    use crate::util::hex;

    pub const TOKEN: &str = "0123456789abcdef0123456789abcdef";
    pub const ROOM: &str = "ODA-7";
    pub const SLOT: u8 = 3;
    pub const SESSION: u64 = 0x1122_3344_5566_7788;

    pub fn render() -> String {
        let (c2s, s2c) = derive_raw(TOKEN, ROOM, SLOT, SESSION);
        let k = keys(TOKEN, ROOM, SLOT, SESSION);
        let mut s = String::new();
        s.push_str("# B2V/2 voice golden vectors (net/blt2-net src/voice/mod.rs vectors::render).\n");
        s.push_str("# B2W_REGEN=1 cargo test --test voice rewrites this file after a deliberate change.\n");
        s.push_str(&format!("token = {}\nroom = {}\nslot = {}\nsession = {:016x}\n", TOKEN, ROOM, SLOT, SESSION));
        s.push_str(&format!("k_c2s = {}\nk_s2c = {}\n", hex(&c2s), hex(&s2c)));
        let hello = Hello { room_id: ROOM.into(), slot: SLOT, client_time_ms: 1_761_000_000_123, proto: PROTO };
        s.push_str(&format!("hello = {}\n", hex(&seal(kind::HELLO, SESSION, 1, &hello.encode(), &k.c2s))));
        let w = Welcome { proto: PROTO, frame_ms: FRAME_MS, max_speakers: 4, member_kbps: 64, members: 0x09, room_kbps: 2048 };
        s.push_str(&format!("welcome = {}\n", hex(&seal(kind::WELCOME, SESSION, 1, &w.encode(), &k.s2c))));
        let f = Frame { frame_seq: 42, flags: frame_flag::START, level: 200, t_send_us: 0xDEAD_BEEF, opus: vec![0xF8, 0xFF, 0xFE] };
        s.push_str(&format!("frame = {}\n", hex(&seal(kind::FRAME, SESSION, 2, &f.encode(), &k.c2s))));
        let mut fb = vec![5u8, 0];
        f.encode_into(&mut fb);
        s.push_str(&format!("frame_fwd = {}\n", hex(&seal(kind::FRAME_FWD, SESSION, 2, &fb, &k.s2c))));
        let end = Frame { frame_seq: 43, flags: frame_flag::END, level: 0, t_send_us: 7, opus: vec![] };
        s.push_str(&format!("frame_end = {}\n", hex(&seal(kind::FRAME, SESSION, 3, &end.encode(), &k.c2s))));
        s.push_str(&format!("ping = {}\n", hex(&seal(kind::PING, SESSION, 4, &ping_body(77, true), &k.c2s))));
        s.push_str(&format!("pong = {}\n", hex(&seal(kind::PONG, SESSION, 3, &pong_body(77, 0x28, 0x20), &k.s2c))));
        s.push_str(&format!("reject = {}\n", hex(&seal(kind::REJECT, SESSION, 4, &code_body(reject::FULL), &k.s2c))));
        s.push_str(&format!("bye = {}\n", hex(&seal(kind::BYE, SESSION, 5, &code_body(bye::QUIT), &k.c2s))));
        s
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bodies_roundtrip_and_reject_noncanonical() {
        let h = Hello { room_id: "ODA-12".into(), slot: 5, client_time_ms: 99, proto: PROTO };
        assert_eq!(Hello::decode(&h.encode()), Some(h.clone()));
        let mut bad = h.encode();
        bad[0] = 0;
        assert!(Hello::decode(&bad).is_none());
        let mut bad = h.encode();
        let n = bad.len();
        bad[n - 1] = 1; // reserved
        assert!(Hello::decode(&bad).is_none());
        let f = Frame { frame_seq: 1, flags: frame_flag::START, level: 3, t_send_us: 9, opus: vec![1, 2, 3] };
        assert_eq!(Frame::decode(&f.encode()), Some(f.clone()));
        let mut e = f.encode();
        e[4] = 0x80; // unknown flag
        assert!(Frame::decode(&e).is_none());
        let end_with_audio = Frame { frame_seq: 2, flags: frame_flag::END, level: 0, t_send_us: 0, opus: vec![1] };
        assert!(Frame::decode(&end_with_audio.encode()).is_none());
        let empty_audio = Frame { frame_seq: 2, flags: 0, level: 0, t_send_us: 0, opus: vec![] };
        assert!(Frame::decode(&empty_audio.encode()).is_none());
        let w = Welcome { proto: 1, frame_ms: 20, max_speakers: 4, member_kbps: 64, members: 3, room_kbps: 1 };
        assert_eq!(Welcome::decode(&w.encode()), Some(w));
    }

    #[test]
    fn header_and_tag() {
        let k = keys("tok", "ODA-1", 2, 5);
        let d = seal(kind::PING, 5, 1, &ping_body(1, false), &k.c2s);
        let h = parse_header(&d).unwrap();
        assert_eq!((h.kind, h.session_id, h.seq), (kind::PING, 5, 1));
        assert!(verify(&d, &k.c2s));
        assert!(!verify(&d, &k.s2c), "directions differ");
        let other = keys("tok", "ODA-1", 3, 5);
        assert!(!verify(&d, &other.c2s), "another seat's key");
        let mut t = d.clone();
        t[17] ^= 1;
        assert!(!verify(&t, &k.c2s));
        // the frame body is not readable on the wire
        let f = Frame { frame_seq: 1, flags: frame_flag::START, level: 3, t_send_us: 9, opus: vec![0xAB; 40] };
        let fd = seal(kind::FRAME, 5, 2, &f.encode(), &k.c2s);
        assert!(!fd.windows(8).any(|w| w == [0xAB; 8]));
        assert_eq!(Frame::decode(body(&open(&fd, &k.c2s).unwrap())), Some(f));
        // the B2W/3 magic is not voice
        let mut g = d.clone();
        g[1] = 0x57;
        assert!(!is_voice(&g) && parse_header(&g).is_none());
    }

    #[test]
    fn replay_window() {
        let mut w = ReplayWindow::default();
        assert!(w.check(1) && w.commit(1));
        assert!(!w.check(1));
        assert!(w.check(70) && w.commit(70));
        assert!(!w.check(6), "older than the window");
        assert!(w.check(10) && !w.commit(10));
        assert!(!w.check(10));
    }
}
