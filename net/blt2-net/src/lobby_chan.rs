//! SEC-2 (3.5): B2L/3, the authenticated and encrypted lobby channel
//! (`docs/v35/SEC-2_PROTOCOL.md` is the normative description; the C++ twin
//! is `app20/app/lobby_chan.cpp`, both checked against
//! `tests/golden/lobby_chan_v1.txt`).
//!
//! A one-way authenticated Noise NK handshake (`Noise_NK_25519_ChaChaPoly_SHA256`,
//! prologue `B2L/3 lobby`): the client knows the server's static X25519 key
//! (pinned in the app, remembered on first use, or fetched per run on a LAN),
//! the server stays the only authenticated side; a player proves its seat with
//! its `player_token`, which now travels only inside the channel, as does every
//! relay ticket (`b2t1.<id>.<secret>`).
//!
//! The lobby keeps its shape: TCP, one request per connection, the same JSON
//! texts. A connection carries at most `KEYQ`, then at most `HS1`, then exactly
//! one `REQ`; the server answers each frame (`KEYS`, `HS2`, `RESP`) or refuses
//! with `ERR` and closes. A session (from one handshake) serves many
//! connections: a request names it by its 16-byte id and carries a counter that
//! is the AEAD nonce of both the request (client -> server key) and its
//! response (server -> client key); the server keeps a 128-wide replay window
//! per session.
//!
//! The first byte tells an old (3.1, plaintext JSON) client apart: `{` or `"`. The 3.5
//! server never serves it; it answers with a JSON refusal the 3.1 app can show
//! ([`legacy_refusal`]). Frames start with `B2L3\n`, so a 3.1 server answers a
//! 3.5 client at once with its own JSON error line, which the 3.5 client shows
//! as "the server is older".

use std::collections::HashMap;
use std::io::{Read, Write};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::time::{Duration, Instant};

use chacha20poly1305::aead::{AeadInPlace, KeyInit};
use chacha20poly1305::{ChaCha20Poly1305, Key, Nonce, Tag};
use hmac::{Hmac, KeyInit as HmacKeyInit, Mac};
use sha2::{Digest, Sha256};
use x25519_dalek::{PublicKey, StaticSecret};

use crate::transport::antireplay::ReplayWindow;
use crate::util::{hex, os_random, unhex};

type HmacSha256 = Hmac<Sha256>;

/// Every frame starts with these five bytes (the `\n` makes a 3.1 server, which
/// reads one JSON line, answer at once).
pub const MAGIC: &[u8; 5] = b"B2L3\n";
/// magic (5) | kind (1) | body length (u16 LE)
pub const HDR_LEN: usize = 8;
pub const MAX_BODY: usize = 65535;
/// The Noise protocol name: exactly 32 bytes, so it is the initial `h` as is.
pub const PROTOCOL_NAME: &[u8; 32] = b"Noise_NK_25519_ChaChaPoly_SHA256";
pub const PROLOGUE: &[u8] = b"B2L/3 lobby";
/// The key id label: kid = SHA-256(KID_LABEL | server_pub)[0..8].
pub const KID_LABEL: &[u8] = b"B2L3 kid";
/// SEC-3 hook: label prefix of [`export`].
pub const EXPORT_LABEL: &[u8] = b"B2L3 export ";

pub const K_KEYQ: u8 = 0x01;
pub const K_KEYS: u8 = 0x02;
pub const K_HS1: u8 = 0x03;
pub const K_HS2: u8 = 0x04;
pub const K_REQ: u8 = 0x05;
pub const K_RESP: u8 = 0x06;
pub const K_ERR: u8 = 0x0f;

/// `ERR` codes (cleartext, unauthenticated: hints only).
pub const E_UNKNOWN_KEY: u8 = 1;
pub const E_UNKNOWN_SESSION: u8 = 2;
pub const E_BAD_FRAME: u8 = 3;
pub const E_AUTH: u8 = 4;
pub const E_BUSY: u8 = 5;
pub const E_TOO_LARGE: u8 = 6;

pub const HS1_LEN: usize = 8 + 32 + 16;
pub const HS2_PAYLOAD_LEN: usize = 24;
pub const HS2_LEN: usize = 32 + HS2_PAYLOAD_LEN + 16;
/// sid (16) | ctr (8)
pub const REQ_PREFIX: usize = 24;
pub const TAG_LEN: usize = 16;
/// Counters are 1..=CTR_MAX (the replay window's sequence space); a client
/// handshakes again long before (`CLIENT_CTR_LIMIT`).
pub const CTR_MAX: u64 = u32::MAX as u64;
pub const CLIENT_CTR_LIMIT: u64 = 1 << 31;
/// The most keys a server holds (rotation: old and new).
pub const MAX_SERVER_KEYS: usize = 2;
/// The most frames one connection may carry (KEYQ, HS1, REQ).
pub const MAX_FRAMES_PER_CONN: usize = 3;

// ------------------------------------------------------------------ primitives

pub fn sha256(parts: &[&[u8]]) -> [u8; 32] {
    let mut h = Sha256::new();
    for p in parts {
        h.update(p);
    }
    let o = h.finalize();
    let mut a = [0u8; 32];
    a.copy_from_slice(&o);
    a
}

fn hmac(key: &[u8], parts: &[&[u8]]) -> [u8; 32] {
    let mut m = <HmacSha256 as HmacKeyInit>::new_from_slice(key).expect("hmac key");
    for p in parts {
        m.update(p);
    }
    let o = m.finalize().into_bytes();
    let mut a = [0u8; 32];
    a.copy_from_slice(&o);
    a
}

/// Noise HKDF(ck, ikm) with three outputs (the third is the exporter of
/// `split`; the first two are Noise's own).
fn hkdf3(ck: &[u8; 32], ikm: &[u8]) -> ([u8; 32], [u8; 32], [u8; 32]) {
    let t = hmac(ck, &[ikm]);
    let o1 = hmac(&t, &[&[1u8]]);
    let o2 = hmac(&t, &[&o1, &[2u8]]);
    let o3 = hmac(&t, &[&o2, &[3u8]]);
    (o1, o2, o3)
}

fn nonce12(n: u64) -> [u8; 12] {
    let mut b = [0u8; 12];
    b[4..].copy_from_slice(&n.to_le_bytes());
    b
}

/// ChaCha20-Poly1305 (RFC 8439): ciphertext | tag.
pub fn aead_seal(key: &[u8; 32], n: u64, ad: &[u8], plain: &[u8]) -> Vec<u8> {
    let c = ChaCha20Poly1305::new(Key::from_slice(key));
    let mut buf = plain.to_vec();
    let tag = c.encrypt_in_place_detached(Nonce::from_slice(&nonce12(n)), ad, &mut buf).expect("aead length");
    buf.extend_from_slice(&tag);
    buf
}

pub fn aead_open(key: &[u8; 32], n: u64, ad: &[u8], sealed: &[u8]) -> Option<Vec<u8>> {
    if sealed.len() < TAG_LEN {
        return None;
    }
    let (ct, tag) = sealed.split_at(sealed.len() - TAG_LEN);
    let c = ChaCha20Poly1305::new(Key::from_slice(key));
    let mut buf = ct.to_vec();
    c.decrypt_in_place_detached(Nonce::from_slice(&nonce12(n)), ad, &mut buf, Tag::from_slice(tag)).ok()?;
    Some(buf)
}

/// X25519; None for a non-contributory (low-order) result.
fn dh(secret: &[u8; 32], public: &[u8; 32]) -> Option<[u8; 32]> {
    let s = StaticSecret::from(*secret);
    let shared = s.diffie_hellman(&PublicKey::from(*public));
    if !shared.was_contributory() {
        return None;
    }
    Some(*shared.as_bytes())
}

pub fn public_of(secret: &[u8; 32]) -> [u8; 32] {
    PublicKey::from(&StaticSecret::from(*secret)).to_bytes()
}

pub fn kid_of(public: &[u8; 32]) -> [u8; 8] {
    let h = sha256(&[KID_LABEL, public]);
    let mut k = [0u8; 8];
    k.copy_from_slice(&h[..8]);
    k
}

/// What a person compares (the server's status line, the docs): the key id,
/// 16 hex digits in four groups.
pub fn fingerprint(public: &[u8; 32]) -> String {
    let h = hex(&kid_of(public));
    format!("{}-{}-{}-{}", &h[0..4], &h[4..8], &h[8..12], &h[12..16])
}

pub fn random32() -> [u8; 32] {
    let mut b = [0u8; 32];
    os_random(&mut b);
    b
}

/// SEC-3 hook: a per-session secret for `label` / `context` (HKDF-Expand with
/// the session's exporter as PRK). See SEC-2_PROTOCOL.md §9.
pub fn export(exporter: &[u8; 32], label: &str, context: &[u8]) -> [u8; 32] {
    hmac(exporter, &[EXPORT_LABEL, label.as_bytes(), &[0u8], context, &[1u8]])
}

// ------------------------------------------------------------------ frames

pub fn frame(kind: u8, body: &[u8]) -> Vec<u8> {
    assert!(body.len() <= MAX_BODY);
    let mut f = Vec::with_capacity(HDR_LEN + body.len());
    f.extend_from_slice(MAGIC);
    f.push(kind);
    f.extend_from_slice(&(body.len() as u16).to_le_bytes());
    f.extend_from_slice(body);
    f
}

pub fn header(kind: u8, len: usize) -> [u8; HDR_LEN] {
    let mut h = [0u8; HDR_LEN];
    h[..5].copy_from_slice(MAGIC);
    h[5] = kind;
    h[6..8].copy_from_slice(&(len as u16).to_le_bytes());
    h
}

/// (kind, body length) of a frame header; None if it is not a B2L/3 header.
pub fn parse_header(h: &[u8]) -> Option<(u8, usize)> {
    if h.len() < HDR_LEN || &h[..5] != MAGIC {
        return None;
    }
    Some((h[5], u16::from_le_bytes([h[6], h[7]]) as usize))
}

pub fn err_frame(code: u8) -> Vec<u8> {
    frame(K_ERR, &[code])
}

fn req_ad(kind: u8, body_len: usize, sid: &[u8; 16], ctr: u64) -> Vec<u8> {
    let mut ad = Vec::with_capacity(HDR_LEN + REQ_PREFIX);
    ad.extend_from_slice(&header(kind, body_len));
    ad.extend_from_slice(sid);
    ad.extend_from_slice(&ctr.to_le_bytes());
    ad
}

/// REQ / RESP body: sid | ctr | AEAD(key, ctr, header | sid | ctr, plain).
pub fn seal_record(kind: u8, key: &[u8; 32], sid: &[u8; 16], ctr: u64, plain: &[u8]) -> Option<Vec<u8>> {
    let body_len = REQ_PREFIX + plain.len() + TAG_LEN;
    if body_len > MAX_BODY {
        return None;
    }
    let ad = req_ad(kind, body_len, sid, ctr);
    let mut body = Vec::with_capacity(body_len);
    body.extend_from_slice(sid);
    body.extend_from_slice(&ctr.to_le_bytes());
    body.extend_from_slice(&aead_seal(key, ctr, &ad, plain));
    Some(frame(kind, &body))
}

/// (sid, ctr) of a REQ / RESP body.
pub fn record_ids(body: &[u8]) -> Option<([u8; 16], u64)> {
    if body.len() < REQ_PREFIX + TAG_LEN {
        return None;
    }
    let mut sid = [0u8; 16];
    sid.copy_from_slice(&body[..16]);
    let ctr = u64::from_le_bytes(body[16..24].try_into().ok()?);
    Some((sid, ctr))
}

pub fn open_record(kind: u8, key: &[u8; 32], body: &[u8]) -> Option<([u8; 16], u64, Vec<u8>)> {
    let (sid, ctr) = record_ids(body)?;
    let ad = req_ad(kind, body.len(), &sid, ctr);
    let plain = aead_open(key, ctr, &ad, &body[REQ_PREFIX..])?;
    Some((sid, ctr, plain))
}

// ------------------------------------------------------------------ Noise NK

#[derive(Clone)]
struct SymState {
    ck: [u8; 32],
    h: [u8; 32],
    k: Option<[u8; 32]>,
    n: u64,
}

impl SymState {
    fn new(rs: &[u8; 32]) -> Self {
        let mut s = SymState { ck: *PROTOCOL_NAME, h: *PROTOCOL_NAME, k: None, n: 0 };
        s.mix_hash(PROLOGUE);
        s.mix_hash(rs); // NK pre-message: <- s
        s
    }
    fn mix_hash(&mut self, data: &[u8]) {
        self.h = sha256(&[&self.h, data]);
    }
    fn mix_key(&mut self, ikm: &[u8]) {
        let (ck, k, _) = hkdf3(&self.ck, ikm);
        self.ck = ck;
        self.k = Some(k);
        self.n = 0;
    }
    fn encrypt_and_hash(&mut self, plain: &[u8]) -> Vec<u8> {
        let k = self.k.expect("NK: a key before every payload");
        let ct = aead_seal(&k, self.n, &self.h, plain);
        self.n += 1;
        self.mix_hash(&ct);
        ct
    }
    fn decrypt_and_hash(&mut self, ct: &[u8]) -> Option<Vec<u8>> {
        let k = self.k?;
        let p = aead_open(&k, self.n, &self.h, ct)?;
        self.n += 1;
        self.mix_hash(ct);
        Some(p)
    }
    /// (initiator -> responder, responder -> initiator, exporter)
    fn split(&self) -> ([u8; 32], [u8; 32], [u8; 32]) {
        hkdf3(&self.ck, &[])
    }
}

/// Transport keys of one session.
#[derive(Clone, PartialEq, Eq)]
pub struct SessionKeys {
    pub c2s: [u8; 32],
    pub s2c: [u8; 32],
    pub exporter: [u8; 32],
    /// the handshake hash (channel binding)
    pub h: [u8; 32],
}

impl std::fmt::Debug for SessionKeys {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "SessionKeys(h={})", hex(&self.h[..8]))
    }
}

/// The client's half-done handshake.
pub struct ClientHs {
    sym: SymState,
    e: [u8; 32],
    pub server_pub: [u8; 32],
}

/// HS1 body for the server key `rs`, with the ephemeral secret `e` (random in
/// use, fixed in the vectors).
pub fn client_hs1(rs: &[u8; 32], e: [u8; 32]) -> Option<(Vec<u8>, ClientHs)> {
    let mut sym = SymState::new(rs);
    let e_pub = public_of(&e);
    sym.mix_hash(&e_pub);
    sym.mix_key(&dh(&e, rs)?);
    let tag = sym.encrypt_and_hash(&[]);
    let mut body = Vec::with_capacity(HS1_LEN);
    body.extend_from_slice(&kid_of(rs));
    body.extend_from_slice(&e_pub);
    body.extend_from_slice(&tag);
    Some((body, ClientHs { sym, e, server_pub: *rs }))
}

/// A finished client handshake.
#[derive(Clone, Debug)]
pub struct ClientSession {
    pub sid: [u8; 16],
    pub keys: SessionKeys,
    pub idle_ttl_s: u32,
    pub server_pub: [u8; 32],
    next_ctr: u64,
}

impl ClientSession {
    /// The counter of the next request (1, 2, ...); None once the session
    /// should be replaced.
    pub fn take_ctr(&mut self) -> Option<u64> {
        if self.next_ctr >= CLIENT_CTR_LIMIT {
            return None;
        }
        let c = self.next_ctr;
        self.next_ctr += 1;
        Some(c)
    }
    pub fn seal_request(&mut self, plain: &[u8]) -> Option<(Vec<u8>, u64)> {
        let ctr = self.take_ctr()?;
        Some((seal_record(K_REQ, &self.keys.c2s, &self.sid, ctr, plain)?, ctr))
    }
    /// The response to the request `ctr` (RESP body).
    pub fn open_response(&self, ctr: u64, body: &[u8]) -> Option<Vec<u8>> {
        let (sid, c, plain) = open_record(K_RESP, &self.keys.s2c, body)?;
        if sid != self.sid || c != ctr {
            return None;
        }
        Some(plain)
    }
}

pub fn client_hs2(hs: ClientHs, body: &[u8]) -> Option<ClientSession> {
    if body.len() != HS2_LEN {
        return None;
    }
    let mut sym = hs.sym;
    let mut re = [0u8; 32];
    re.copy_from_slice(&body[..32]);
    sym.mix_hash(&re);
    sym.mix_key(&dh(&hs.e, &re)?);
    let p = sym.decrypt_and_hash(&body[32..])?;
    if p.len() != HS2_PAYLOAD_LEN {
        return None;
    }
    let (c2s, s2c, exporter) = sym.split();
    let mut sid = [0u8; 16];
    sid.copy_from_slice(&p[..16]);
    let idle_ttl_s = u32::from_le_bytes(p[16..20].try_into().ok()?);
    Some(ClientSession {
        sid,
        keys: SessionKeys { c2s, s2c, exporter, h: sym.h },
        idle_ttl_s,
        server_pub: hs.server_pub,
        next_ctr: 1,
    })
}

/// Server side of the handshake: (HS2 body, sid, keys); `e` and `sid` random
/// in use, fixed in the vectors.
pub fn server_hs(
    s: &[u8; 32],
    s_pub: &[u8; 32],
    hs1: &[u8],
    e: [u8; 32],
    sid: [u8; 16],
    idle_ttl_s: u32,
) -> Result<(Vec<u8>, SessionKeys), u8> {
    if hs1.len() != HS1_LEN {
        return Err(E_BAD_FRAME);
    }
    if hs1[..8] != kid_of(s_pub) {
        return Err(E_UNKNOWN_KEY);
    }
    let mut sym = SymState::new(s_pub);
    let mut re = [0u8; 32];
    re.copy_from_slice(&hs1[8..40]);
    sym.mix_hash(&re);
    sym.mix_key(&dh(s, &re).ok_or(E_AUTH)?);
    sym.decrypt_and_hash(&hs1[40..]).ok_or(E_AUTH)?;
    let e_pub = public_of(&e);
    sym.mix_hash(&e_pub);
    sym.mix_key(&dh(&e, &re).ok_or(E_AUTH)?);
    let mut payload = [0u8; HS2_PAYLOAD_LEN];
    payload[..16].copy_from_slice(&sid);
    payload[16..20].copy_from_slice(&idle_ttl_s.to_le_bytes());
    let ct = sym.encrypt_and_hash(&payload);
    let (c2s, s2c, exporter) = sym.split();
    let mut body = Vec::with_capacity(HS2_LEN);
    body.extend_from_slice(&e_pub);
    body.extend_from_slice(&ct);
    Ok((body, SessionKeys { c2s, s2c, exporter, h: sym.h }))
}

// ------------------------------------------------------------------ server keys and sessions

/// The server's static key pairs (1 or 2: rotation). Debug never prints a
/// secret.
#[derive(Clone, Default)]
pub struct ServerKeys {
    keys: Vec<([u8; 32], [u8; 32])>,
}

impl std::fmt::Debug for ServerKeys {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let fps: Vec<String> = self.keys.iter().map(|(_, p)| fingerprint(p)).collect();
        write!(f, "ServerKeys({:?})", fps)
    }
}

impl ServerKeys {
    pub fn from_secrets(secrets: &[[u8; 32]]) -> Self {
        ServerKeys { keys: secrets.iter().take(MAX_SERVER_KEYS).map(|s| (*s, public_of(s))).collect() }
    }
    /// A fresh key for this run (LAN rooms, local tests).
    pub fn random() -> Self {
        Self::from_secrets(&[random32()])
    }
    pub fn is_empty(&self) -> bool {
        self.keys.is_empty()
    }
    pub fn publics(&self) -> Vec<[u8; 32]> {
        self.keys.iter().map(|(_, p)| *p).collect()
    }
    fn by_kid(&self, kid: &[u8]) -> Option<&([u8; 32], [u8; 32])> {
        self.keys.iter().find(|(_, p)| kid_of(p)[..] == *kid)
    }
}

/// Key file: one line of 64 hex digits (the X25519 secret), mode 0600.
pub fn read_key_file(path: &str) -> Result<[u8; 32], String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {}", path, e))?;
    let line = text.lines().map(|l| l.trim()).find(|l| !l.is_empty() && !l.starts_with('#')).unwrap_or("");
    let b = unhex(line).ok_or_else(|| format!("{}: not hex", path))?;
    if b.len() != 32 {
        return Err(format!("{}: want 32 bytes, got {}", path, b.len()));
    }
    let mut k = [0u8; 32];
    k.copy_from_slice(&b);
    Ok(k)
}

/// Writes a new key file (refuses to overwrite one); returns the public key.
pub fn generate_key_file(path: &str) -> Result<[u8; 32], String> {
    use std::fs::OpenOptions;
    let mut o = OpenOptions::new();
    o.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        o.mode(0o600);
    }
    let mut f = o.open(path).map_err(|e| format!("{}: {}", path, e))?;
    let s = random32();
    let line = format!("# blt2-server lobby key (B2L/3); never copy this file off the server\n{}\n", hex(&s));
    f.write_all(line.as_bytes()).map_err(|e| format!("{}: {}", path, e))?;
    Ok(public_of(&s))
}

/// Session limits.
#[derive(Clone, Debug)]
pub struct ChanLimits {
    pub max_sessions: usize,
    pub per_ip_sessions: usize,
    pub idle_ttl_s: u32,
}

impl Default for ChanLimits {
    fn default() -> Self {
        ChanLimits { max_sessions: 4096, per_ip_sessions: 64, idle_ttl_s: 600 }
    }
}

struct Session {
    keys: SessionKeys,
    window: ReplayWindow,
    ip: IpAddr,
    last_us: u64,
}

/// Counters of the channel (the server's stats line).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ChanStats {
    pub handshakes: u64,
    pub requests: u64,
    pub keyq: u64,
    pub legacy: u64,
    pub refused: u64,
    pub evicted: u64,
}

/// What one frame asks the connection to do.
#[derive(Debug, PartialEq, Eq)]
pub enum FrameOut {
    /// write this frame and keep reading (KEYS, HS2)
    Reply(Vec<u8>),
    /// the request: run `plain` (a JSON text) and answer with
    /// [`seal_response`]; then close
    Request { sid: [u8; 16], ctr: u64, s2c: [u8; 32], plain: Vec<u8> },
    /// write `ERR code` and close; `strike` = garbage / forgery (the abuse table)
    Refuse { code: u8, strike: bool },
}

/// Per-connection frame order (KEYQ? HS1? REQ).
#[derive(Debug, Default, Clone)]
pub struct ConnState {
    frames: usize,
    hs_done: bool,
}

/// The server side: keys and the session table (one mutex, short critical
/// sections: no IO under it).
pub struct ServerChan {
    keys: ServerKeys,
    limits: ChanLimits,
    sessions: std::sync::Mutex<(HashMap<[u8; 16], Session>, ChanStats)>,
}

impl ServerChan {
    pub fn new(keys: ServerKeys, limits: ChanLimits) -> Self {
        assert!(!keys.is_empty(), "lobby channel without a key");
        ServerChan { keys, limits, sessions: std::sync::Mutex::new((HashMap::new(), ChanStats::default())) }
    }

    pub fn keys(&self) -> &ServerKeys {
        &self.keys
    }

    pub fn stats(&self) -> ChanStats {
        self.sessions.lock().map(|g| g.1.clone()).unwrap_or_default()
    }

    pub fn session_count(&self) -> usize {
        self.sessions.lock().map(|g| g.0.len()).unwrap_or(0)
    }

    pub fn note_legacy(&self) {
        if let Ok(mut g) = self.sessions.lock() {
            g.1.legacy += 1;
        }
    }

    fn refuse(&self, code: u8, strike: bool) -> FrameOut {
        if let Ok(mut g) = self.sessions.lock() {
            g.1.refused += 1;
        }
        FrameOut::Refuse { code, strike }
    }

    /// One frame of a connection. `ip` = the source's limit key.
    pub fn on_frame(&self, st: &mut ConnState, kind: u8, body: &[u8], ip: IpAddr, now_us: u64) -> FrameOut {
        st.frames += 1;
        if st.frames > MAX_FRAMES_PER_CONN {
            return self.refuse(E_BAD_FRAME, true);
        }
        match kind {
            K_KEYQ if st.frames == 1 && body.is_empty() => {
                let pubs = self.keys.publics();
                let mut b = vec![pubs.len() as u8];
                for p in &pubs {
                    b.extend_from_slice(p);
                }
                if let Ok(mut g) = self.sessions.lock() {
                    g.1.keyq += 1;
                }
                FrameOut::Reply(frame(K_KEYS, &b))
            }
            K_HS1 if !st.hs_done => {
                st.hs_done = true;
                if body.len() != HS1_LEN {
                    return self.refuse(E_BAD_FRAME, true);
                }
                let Some((s, p)) = self.keys.by_kid(&body[..8]) else {
                    return self.refuse(E_UNKNOWN_KEY, false);
                };
                let mut sid = [0u8; 16];
                os_random(&mut sid);
                match server_hs(s, p, body, random32(), sid, self.limits.idle_ttl_s) {
                    Ok((hs2, keys)) => {
                        self.insert(sid, keys, ip, now_us);
                        FrameOut::Reply(frame(K_HS2, &hs2))
                    }
                    Err(code) => self.refuse(code, code != E_UNKNOWN_KEY),
                }
            }
            K_REQ => self.on_request(body, now_us),
            _ => self.refuse(E_BAD_FRAME, true),
        }
    }

    fn on_request(&self, body: &[u8], now_us: u64) -> FrameOut {
        let Some((sid, ctr)) = record_ids(body) else {
            return self.refuse(E_BAD_FRAME, true);
        };
        if ctr == 0 || ctr > CTR_MAX {
            return self.refuse(E_AUTH, true);
        }
        let mut g = match self.sessions.lock() {
            Ok(g) => g,
            Err(_) => return FrameOut::Refuse { code: E_BUSY, strike: false },
        };
        let idle_us = self.limits.idle_ttl_s as u64 * 1_000_000;
        let (out, ok) = match g.0.get_mut(&sid) {
            None => (FrameOut::Refuse { code: E_UNKNOWN_SESSION, strike: false }, false),
            Some(s) if now_us.saturating_sub(s.last_us) > idle_us => {
                (FrameOut::Refuse { code: E_UNKNOWN_SESSION, strike: false }, false)
            }
            Some(s) => {
                if !s.window.check(ctr as u32) {
                    (FrameOut::Refuse { code: E_AUTH, strike: false }, false)
                } else {
                    match open_record(K_REQ, &s.keys.c2s, body) {
                        Some((_, _, plain)) => {
                            s.window.accept(ctr as u32);
                            s.last_us = now_us;
                            (FrameOut::Request { sid, ctr, s2c: s.keys.s2c, plain }, true)
                        }
                        None => (FrameOut::Refuse { code: E_AUTH, strike: true }, false),
                    }
                }
            }
        };
        if ok {
            g.1.requests += 1;
        } else {
            g.1.refused += 1;
            if let FrameOut::Refuse { code: E_UNKNOWN_SESSION, .. } = out {
                g.0.remove(&sid); // an idle-expired session goes for good
            }
        }
        out
    }

    fn insert(&self, sid: [u8; 16], keys: SessionKeys, ip: IpAddr, now_us: u64) {
        let Ok(mut g) = self.sessions.lock() else { return };
        let idle_us = self.limits.idle_ttl_s as u64 * 1_000_000;
        let before = g.0.len();
        g.0.retain(|_, s| now_us.saturating_sub(s.last_us) <= idle_us);
        let mut evicted = (before - g.0.len()) as u64;
        // per source, then overall: the least recently used goes
        loop {
            let same_ip = g.0.values().filter(|s| s.ip == ip).count();
            let full = g.0.len() >= self.limits.max_sessions;
            if same_ip < self.limits.per_ip_sessions && !full {
                break;
            }
            let victim = g
                .0
                .iter()
                .filter(|(_, s)| !(same_ip >= self.limits.per_ip_sessions) || s.ip == ip)
                .min_by_key(|(_, s)| s.last_us)
                .map(|(k, _)| *k);
            match victim {
                Some(k) => {
                    g.0.remove(&k);
                    evicted += 1;
                }
                None => break,
            }
        }
        g.0.insert(sid, Session { keys, window: ReplayWindow::new(), ip, last_us: now_us });
        g.1.handshakes += 1;
        g.1.evicted += evicted;
    }
}

/// The RESP frame of a request.
pub fn seal_response(sid: &[u8; 16], ctr: u64, s2c: &[u8; 32], plain: &[u8]) -> Option<Vec<u8>> {
    seal_record(K_RESP, s2c, sid, ctr, plain)
}

// ------------------------------------------------------------------ the 3.1 refusal

/// A 3.1 request line starts with `{` (an object) or `"` (`"ListRooms"`).
pub fn is_legacy_first_byte(b: u8) -> bool {
    b == b'{' || b == b'"'
}

/// The sentinel room a 3.1 app lists (it shows "Farkli surum" for a room
/// whose net_proto is not its own 2).
pub const LEGACY_ROOM_ID: &str = "surum-3.5";
pub const LEGACY_ROOM_NAME: &str = "Yeni sürüm gerekli (3.5)";
pub const LEGACY_HOST_NAME: &str = "Sunucu";
pub const LEGACY_NET_PROTO: u32 = 3;
/// What a 3.1 app's other requests get (problem_from_lobby_message: Other,
/// the text under "Ayrinti"). ASCII Turkish like every server text.
pub const LEGACY_ERROR: &str = "Bu sunucu oyunun 3.5 surumunu istiyor. Oyunu guncelleyin.";

/// The JSON line (no newline) a 3.5 server sends to a plaintext (3.1) request.
pub fn legacy_refusal(line: &[u8], mode: &str) -> String {
    let req = std::str::from_utf8(line).ok().and_then(|s| serde_json::from_str::<serde_json::Value>(s.trim()).ok());
    let list = matches!(&req, Some(serde_json::Value::String(s)) if s == "ListRooms");
    if list {
        serde_json::json!({"RoomList": {"rooms": [{
            "room_id": LEGACY_ROOM_ID,
            "room_name": LEGACY_ROOM_NAME,
            "host_name": LEGACY_HOST_NAME,
            "player_count": 0,
            "max_players": 8,
            "in_game": false,
            "net_proto": LEGACY_NET_PROTO,
            "mode": mode,
        }]}})
        .to_string()
    } else {
        serde_json::json!({"Error": {"message": LEGACY_ERROR}}).to_string()
    }
}

// ------------------------------------------------------------------ a blocking client (tests, tools)

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ChanError {
    Io(String),
    /// the server answered with a JSON line: a 3.1 (plaintext) server
    OldServer(String),
    /// ERR code from the server
    Refused(u8),
    /// the server did not prove the key (HS2 or a response failed to open)
    Auth,
    BadFrame,
}

fn read_full(s: &mut TcpStream, buf: &mut [u8], end: Instant) -> Result<(), ChanError> {
    let mut off = 0;
    while off < buf.len() {
        let left = end.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err(ChanError::Io("deadline".into()));
        }
        let _ = s.set_read_timeout(Some(left.max(Duration::from_millis(1))));
        match s.read(&mut buf[off..]) {
            Ok(0) => return Err(ChanError::Io("closed".into())),
            Ok(n) => off += n,
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(e) => return Err(ChanError::Io(e.to_string())),
        }
    }
    Ok(())
}

/// Reads one frame (kind, body); a `{` first byte = an old server's JSON line.
pub fn read_frame(s: &mut TcpStream, end: Instant) -> Result<(u8, Vec<u8>), ChanError> {
    let mut h = [0u8; HDR_LEN];
    read_full(s, &mut h[..1], end)?;
    if h[0] == b'{' {
        let mut line = vec![b'{'];
        let mut b = [0u8; 1];
        while line.len() < 4096 && read_full(s, &mut b, end).is_ok() && b[0] != b'\n' {
            line.push(b[0]);
        }
        return Err(ChanError::OldServer(String::from_utf8_lossy(&line).into_owned()));
    }
    read_full(s, &mut h[1..], end)?;
    let (kind, len) = parse_header(&h).ok_or(ChanError::BadFrame)?;
    let mut body = vec![0u8; len];
    read_full(s, &mut body, end)?;
    if kind == K_ERR {
        return Err(ChanError::Refused(body.first().copied().unwrap_or(0)));
    }
    Ok((kind, body))
}

/// The server's public keys (KEYQ; unauthenticated: trust on first use).
pub fn fetch_keys(addr: SocketAddr, timeout: Duration) -> Result<Vec<[u8; 32]>, ChanError> {
    let end = Instant::now() + timeout;
    let mut s = TcpStream::connect_timeout(&addr, timeout).map_err(|e| ChanError::Io(e.to_string()))?;
    s.write_all(&frame(K_KEYQ, &[])).map_err(|e| ChanError::Io(e.to_string()))?;
    let (kind, body) = read_frame(&mut s, end)?;
    if kind != K_KEYS || body.is_empty() || body.len() != 1 + 32 * body[0] as usize {
        return Err(ChanError::BadFrame);
    }
    Ok(body[1..].chunks(32).map(|c| c.try_into().unwrap()).collect())
}

/// A blocking lobby client over B2L/3 (one TCP connection per request, the
/// session kept across them).
pub struct Client {
    pub server_pub: [u8; 32],
    pub session: Option<ClientSession>,
    pub timeout: Duration,
}

impl Client {
    pub fn new(server_pub: [u8; 32]) -> Self {
        Client { server_pub, session: None, timeout: Duration::from_secs(5) }
    }

    /// A client for a server reached by KEYQ (tests, LAN tools).
    pub fn tofu(addr: SocketAddr) -> Result<Self, ChanError> {
        let k = fetch_keys(addr, Duration::from_secs(5))?;
        Ok(Client::new(k[0]))
    }

    /// One request (a JSON text, no newline); the JSON response text. A
    /// forgotten session (server restart, idle) is handshaken again once.
    pub fn request(&mut self, addr: SocketAddr, json: &str) -> Result<String, ChanError> {
        match self.request_once(addr, json) {
            Err(ChanError::Refused(E_UNKNOWN_SESSION)) => {
                self.session = None;
                self.request_once(addr, json)
            }
            r => r,
        }
    }

    fn request_once(&mut self, addr: SocketAddr, json: &str) -> Result<String, ChanError> {
        let end = Instant::now() + self.timeout;
        let mut s = TcpStream::connect_timeout(&addr, self.timeout).map_err(|e| ChanError::Io(e.to_string()))?;
        let _ = s.set_nodelay(true);
        if self.session.as_mut().map_or(true, |x| x.next_ctr >= CLIENT_CTR_LIMIT) {
            let (hs1, hs) = client_hs1(&self.server_pub, random32()).ok_or(ChanError::Auth)?;
            s.write_all(&frame(K_HS1, &hs1)).map_err(|e| ChanError::Io(e.to_string()))?;
            let (kind, body) = read_frame(&mut s, end)?;
            if kind != K_HS2 {
                return Err(ChanError::BadFrame);
            }
            self.session = Some(client_hs2(hs, &body).ok_or(ChanError::Auth)?);
        }
        let sess = self.session.as_mut().expect("session");
        let (req, ctr) = sess.seal_request(json.as_bytes()).ok_or(ChanError::BadFrame)?;
        s.write_all(&req).map_err(|e| ChanError::Io(e.to_string()))?;
        let (kind, body) = read_frame(&mut s, end)?;
        if kind != K_RESP {
            return Err(ChanError::BadFrame);
        }
        let plain = sess.open_response(ctr, &body).ok_or(ChanError::Auth)?;
        String::from_utf8(plain).map_err(|_| ChanError::BadFrame)
    }
}

// ------------------------------------------------------------------ test and tool helpers

fn key_cache() -> &'static std::sync::Mutex<HashMap<SocketAddr, [u8; 32]>> {
    static K: std::sync::OnceLock<std::sync::Mutex<HashMap<SocketAddr, [u8; 32]>>> = std::sync::OnceLock::new();
    K.get_or_init(|| std::sync::Mutex::new(HashMap::new()))
}

/// Tests and tools: the key of the server at `addr` (so [`line_roundtrip`]
/// needs no KEYQ connection).
pub fn remember_key(addr: SocketAddr, public: [u8; 32]) {
    if let Ok(mut m) = key_cache().lock() {
        m.insert(addr, public);
    }
}

/// Tests and tools: one request line through B2L/3 to `addr`, in the shape
/// the plaintext helpers had: `Some(response + "\n")`, `Some("ERR n")` for a
/// channel refusal, None when the server closed without an answer. A fresh
/// session per call (HS1 and REQ on one connection: one connection per call,
/// as before); the key comes from [`remember_key`] or one KEYQ, cached.
pub fn line_roundtrip(addr: SocketAddr, line: &[u8], timeout: Duration) -> Option<String> {
    let cached = key_cache().lock().ok().and_then(|m| m.get(&addr).copied());
    let pk = match cached {
        Some(k) => k,
        None => {
            let k = *fetch_keys(addr, timeout).ok()?.first()?;
            remember_key(addr, k);
            k
        }
    };
    let text = String::from_utf8_lossy(line.strip_suffix(b"\n").unwrap_or(line)).into_owned();
    let mut c = Client::new(pk);
    c.timeout = timeout;
    let mut r = c.request(addr, &text);
    if matches!(r, Err(ChanError::Refused(E_UNKNOWN_KEY)) | Err(ChanError::Auth)) && cached.is_some() {
        // a server restarted on the same address with a new per-run key: fetch it again, once
        let k = *fetch_keys(addr, timeout).ok()?.first()?;
        remember_key(addr, k);
        let mut c = Client::new(k);
        c.timeout = timeout;
        r = c.request(addr, &text);
    }
    match r {
        Ok(r) => Some(r + "\n"),
        Err(ChanError::Refused(code)) => Some(format!("ERR {}", code)),
        Err(_) => None,
    }
}

// ------------------------------------------------------------------ golden vectors

/// The fixed inputs of `tests/golden/lobby_chan_v1.txt` (and of the C++ test).
pub mod vectors {
    pub fn seq(start: u8, n: usize) -> Vec<u8> {
        (0..n).map(|i| start.wrapping_add(i as u8)).collect()
    }
    pub fn k32(start: u8) -> [u8; 32] {
        seq(start, 32).try_into().unwrap()
    }
    pub const REQ1: &str = "\"ListRooms\"";
    pub const RESP1: &str = "{\"RoomList\":{\"rooms\":[]}}";
    pub const REQ2: &str = "{\"PollRoom\":{\"room_id\":\"r1\",\"slot\":0,\"player_token\":\"0123456789abcdef\"}}";
    pub const RESP2: &str = "{\"Error\":{\"message\":\"Oda bulunamadi.\"}}";
}

/// `name hex` lines of the golden file, computed from [`vectors`].
pub fn golden_lines() -> Vec<(String, String)> {
    use vectors::*;
    let mut out: Vec<(String, String)> = Vec::new();
    let mut put = |n: &str, v: &[u8]| out.push((n.to_string(), hex(v)));
    let s = k32(0x01);
    let s_pub = public_of(&s);
    let ce = k32(0x21);
    let se = k32(0x41);
    let sid: [u8; 16] = seq(0x61, 16).try_into().unwrap();
    put("server_secret", &s);
    put("server_pub", &s_pub);
    put("kid", &kid_of(&s_pub));
    put("client_eph_secret", &ce);
    put("client_eph_pub", &public_of(&ce));
    put("server_eph_secret", &se);
    put("server_eph_pub", &public_of(&se));
    put("sid", &sid);
    let (hs1, hs) = client_hs1(&s_pub, ce).unwrap();
    put("hs1_frame", &frame(K_HS1, &hs1));
    let (hs2, keys) = server_hs(&s, &s_pub, &hs1, se, sid, 600).unwrap();
    put("hs2_frame", &frame(K_HS2, &hs2));
    let mut cs = client_hs2(hs, &hs2).unwrap();
    assert_eq!(cs.keys, keys);
    put("handshake_hash", &keys.h);
    put("k_c2s", &keys.c2s);
    put("k_s2c", &keys.s2c);
    put("exporter", &keys.exporter);
    put("export_voice_m1", &export(&keys.exporter, "voice", b"m1"));
    let (r1, c1) = cs.seal_request(REQ1.as_bytes()).unwrap();
    assert_eq!(c1, 1);
    put("req1_frame", &r1);
    put("resp1_frame", &seal_response(&sid, 1, &keys.s2c, RESP1.as_bytes()).unwrap());
    let (r2, c2) = cs.seal_request(REQ2.as_bytes()).unwrap();
    assert_eq!(c2, 2);
    put("req2_frame", &r2);
    put("resp2_frame", &seal_response(&sid, 2, &keys.s2c, RESP2.as_bytes()).unwrap());
    put("keyq_frame", &frame(K_KEYQ, &[]));
    let mut keys_body = vec![1u8];
    keys_body.extend_from_slice(&s_pub);
    put("keys_frame", &frame(K_KEYS, &keys_body));
    put("err_unknown_session_frame", &err_frame(E_UNKNOWN_SESSION));
    put("legacy_list_reply", legacy_refusal(b"\"ListRooms\"", "dedicated").as_bytes());
    put("legacy_error_reply", legacy_refusal(b"{\"CreateRoom\":{}}", "dedicated").as_bytes());
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rfc7748_x25519() {
        // RFC 7748 §5.2, first test vector
        let k: [u8; 32] = unhex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4").unwrap().try_into().unwrap();
        let u: [u8; 32] = unhex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c").unwrap().try_into().unwrap();
        let out = StaticSecret::from(k).diffie_hellman(&PublicKey::from(u));
        assert_eq!(hex(out.as_bytes()), "c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552");
    }

    #[test]
    fn rfc8439_aead() {
        // RFC 8439 §2.8.2
        let key: [u8; 32] = unhex("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f").unwrap().try_into().unwrap();
        let nonce = unhex("070000004041424344454647").unwrap();
        let ad = unhex("50515253c0c1c2c3c4c5c6c7").unwrap();
        let pt = b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
        let c = ChaCha20Poly1305::new(Key::from_slice(&key));
        let mut buf = pt.to_vec();
        let tag = c.encrypt_in_place_detached(Nonce::from_slice(&nonce), &ad, &mut buf).unwrap();
        assert_eq!(hex(&tag), "1ae10b594f09e26a7e902ecbd0600691");
        assert_eq!(&hex(&buf)[..32], "d31a8d34648e60db7b86afbc53ef7ec2");
    }

    #[test]
    fn handshake_and_records_roundtrip() {
        let s = random32();
        let sp = public_of(&s);
        let (hs1, hs) = client_hs1(&sp, random32()).unwrap();
        let mut sid = [0u8; 16];
        os_random(&mut sid);
        let (hs2, keys) = server_hs(&s, &sp, &hs1, random32(), sid, 600).unwrap();
        let mut cs = client_hs2(hs, &hs2).unwrap();
        assert_eq!(cs.keys, keys);
        assert_eq!(cs.sid, sid);
        let (req, ctr) = cs.seal_request(b"hello").unwrap();
        let (_, body) = (parse_header(&req).unwrap(), &req[HDR_LEN..]);
        let (sid2, ctr2, p) = open_record(K_REQ, &keys.c2s, body).unwrap();
        assert_eq!((sid2, ctr2, p.as_slice()), (sid, ctr, &b"hello"[..]));
        let resp = seal_response(&sid, ctr, &keys.s2c, b"world").unwrap();
        assert_eq!(cs.open_response(ctr, &resp[HDR_LEN..]).unwrap(), b"world");
        // the response of another counter does not open
        assert!(cs.open_response(ctr + 1, &resp[HDR_LEN..]).is_none());
    }

    #[test]
    fn wrong_server_key_is_refused() {
        let s = random32();
        let other = public_of(&random32());
        let (hs1, _) = client_hs1(&other, random32()).unwrap();
        assert_eq!(server_hs(&s, &public_of(&s), &hs1, random32(), [0; 16], 600).err(), Some(E_UNKNOWN_KEY));
        // a right kid with a forged tag
        let sp = public_of(&s);
        let (mut hs1, _) = client_hs1(&sp, random32()).unwrap();
        hs1[HS1_LEN - 1] ^= 1;
        assert_eq!(server_hs(&s, &sp, &hs1, random32(), [0; 16], 600).err(), Some(E_AUTH));
    }

    #[test]
    fn impostor_hs2_is_refused_by_the_client() {
        // an attacker without the server secret answers HS1 with its own key
        let s = random32();
        let sp = public_of(&s);
        let (hs1, hs) = client_hs1(&sp, random32()).unwrap();
        let fake = random32();
        let mut hs1_for_fake = hs1.clone();
        hs1_for_fake[..8].copy_from_slice(&kid_of(&public_of(&fake)));
        // the impostor cannot even read HS1 (its DH differs); it makes up an HS2
        let mut hs2 = vec![0u8; HS2_LEN];
        hs2[..32].copy_from_slice(&public_of(&random32()));
        assert!(client_hs2(hs, &hs2).is_none());
    }

    #[test]
    fn low_order_points_are_refused() {
        let s = random32();
        let sp = public_of(&s);
        let mut hs1 = vec![0u8; HS1_LEN];
        hs1[..8].copy_from_slice(&kid_of(&sp));
        // e = 0 (a low-order point): the DH is not contributory
        assert_eq!(server_hs(&s, &sp, &hs1, random32(), [0; 16], 600).err(), Some(E_AUTH));
        assert!(client_hs1(&[0u8; 32], random32()).is_none());
    }

    fn chan() -> (ServerChan, [u8; 32]) {
        let s = random32();
        (ServerChan::new(ServerKeys::from_secrets(&[s]), ChanLimits::default()), public_of(&s))
    }

    fn handshake(sc: &ServerChan, sp: &[u8; 32], ip: IpAddr, now: u64) -> ClientSession {
        let (hs1, hs) = client_hs1(sp, random32()).unwrap();
        let mut st = ConnState::default();
        match sc.on_frame(&mut st, K_HS1, &hs1, ip, now) {
            FrameOut::Reply(f) => client_hs2(hs, &f[HDR_LEN..]).unwrap(),
            o => panic!("{:?}", o),
        }
    }

    fn ip(n: u8) -> IpAddr {
        IpAddr::from([10, 0, 0, n])
    }

    #[test]
    fn replayed_request_is_refused() {
        let (sc, sp) = chan();
        let mut cs = handshake(&sc, &sp, ip(1), 1);
        let (req, _) = cs.seal_request(b"\"ListRooms\"").unwrap();
        let mut st = ConnState::default();
        assert!(matches!(sc.on_frame(&mut st, K_REQ, &req[HDR_LEN..], ip(1), 2), FrameOut::Request { .. }));
        let mut st = ConnState::default();
        assert_eq!(
            sc.on_frame(&mut st, K_REQ, &req[HDR_LEN..], ip(1), 3),
            FrameOut::Refuse { code: E_AUTH, strike: false }
        );
    }

    #[test]
    fn out_of_order_requests_inside_the_window_pass() {
        let (sc, sp) = chan();
        let mut cs = handshake(&sc, &sp, ip(1), 1);
        let a = cs.seal_request(b"1").unwrap().0;
        let b = cs.seal_request(b"2").unwrap().0;
        for f in [&b, &a] {
            let mut st = ConnState::default();
            assert!(matches!(sc.on_frame(&mut st, K_REQ, &f[HDR_LEN..], ip(1), 2), FrameOut::Request { .. }));
        }
    }

    #[test]
    fn tampered_and_truncated_requests_are_refused() {
        let (sc, sp) = chan();
        let mut cs = handshake(&sc, &sp, ip(1), 1);
        let (req, _) = cs.seal_request(b"\"ListRooms\"").unwrap();
        let body = &req[HDR_LEN..];
        for i in 0..body.len() {
            let mut t = body.to_vec();
            t[i] ^= 0x40;
            let mut st = ConnState::default();
            let out = sc.on_frame(&mut st, K_REQ, &t, ip(1), 2);
            assert!(matches!(out, FrameOut::Refuse { .. }), "byte {} flipped: {:?}", i, out);
        }
        for n in 0..body.len() {
            let mut st = ConnState::default();
            assert!(matches!(sc.on_frame(&mut st, K_REQ, &body[..n], ip(1), 2), FrameOut::Refuse { .. }));
        }
        // the original still passes (nothing above was committed)
        let mut st = ConnState::default();
        assert!(matches!(sc.on_frame(&mut st, K_REQ, body, ip(1), 2), FrameOut::Request { .. }));
    }

    #[test]
    fn frame_order_rules() {
        let (sc, sp) = chan();
        let mut st = ConnState::default();
        assert!(matches!(sc.on_frame(&mut st, K_KEYQ, &[], ip(1), 1), FrameOut::Reply(_)));
        let (hs1, _) = client_hs1(&sp, random32()).unwrap();
        assert!(matches!(sc.on_frame(&mut st, K_HS1, &hs1, ip(1), 1), FrameOut::Reply(_)));
        // a second HS1 on the same connection
        assert!(matches!(sc.on_frame(&mut st, K_HS1, &hs1, ip(1), 1), FrameOut::Refuse { code: E_BAD_FRAME, .. }));
        // KEYQ only first
        let mut st = ConnState::default();
        assert!(matches!(sc.on_frame(&mut st, K_HS1, &hs1, ip(1), 1), FrameOut::Reply(_)));
        assert!(matches!(sc.on_frame(&mut st, K_KEYQ, &[], ip(1), 1), FrameOut::Refuse { .. }));
        // server-to-client kinds from a client
        for k in [K_KEYS, K_HS2, K_RESP, K_ERR, 0, 0x7f] {
            let mut st = ConnState::default();
            assert!(matches!(sc.on_frame(&mut st, k, &[0; 40], ip(1), 1), FrameOut::Refuse { code: E_BAD_FRAME, .. }));
        }
    }

    #[test]
    fn idle_sessions_expire_and_are_forgotten() {
        let (sc, sp) = chan();
        let mut cs = handshake(&sc, &sp, ip(1), 1);
        let (req, _) = cs.seal_request(b"x").unwrap();
        let later = 1 + 601 * 1_000_000;
        let mut st = ConnState::default();
        assert_eq!(
            sc.on_frame(&mut st, K_REQ, &req[HDR_LEN..], ip(1), later),
            FrameOut::Refuse { code: E_UNKNOWN_SESSION, strike: false }
        );
        assert_eq!(sc.session_count(), 0);
    }

    #[test]
    fn session_table_is_bounded_per_source_and_overall() {
        let s = random32();
        let sp = public_of(&s);
        let sc = ServerChan::new(
            ServerKeys::from_secrets(&[s]),
            ChanLimits { max_sessions: 10, per_ip_sessions: 3, idle_ttl_s: 600 },
        );
        let first = handshake(&sc, &sp, ip(1), 1);
        for t in 2..6 {
            handshake(&sc, &sp, ip(1), t);
        }
        assert_eq!(sc.session_count(), 3);
        // the oldest of that source went first
        let mut f = first.clone();
        let (req, _) = f.seal_request(b"x").unwrap();
        let mut st = ConnState::default();
        assert_eq!(sc.on_frame(&mut st, K_REQ, &req[HDR_LEN..], ip(1), 10), FrameOut::Refuse { code: E_UNKNOWN_SESSION, strike: false });
        for n in 2..20 {
            handshake(&sc, &sp, ip(n), 100 + n as u64);
        }
        assert!(sc.session_count() <= 10);
    }

    #[test]
    fn two_keys_rotation() {
        let a = random32();
        let b = random32();
        let sc = ServerChan::new(ServerKeys::from_secrets(&[a, b]), ChanLimits::default());
        handshake(&sc, &public_of(&a), ip(1), 1);
        handshake(&sc, &public_of(&b), ip(1), 1);
        let (hs1, _) = client_hs1(&public_of(&random32()), random32()).unwrap();
        let mut st = ConnState::default();
        assert_eq!(sc.on_frame(&mut st, K_HS1, &hs1, ip(1), 1), FrameOut::Refuse { code: E_UNKNOWN_KEY, strike: false });
    }

    #[test]
    fn legacy_refusals_parse_as_the_31_types() {
        use crate::proto::lobby::ServerResponse;
        match serde_json::from_str::<ServerResponse>(&legacy_refusal(b"\"ListRooms\"", "lan")).unwrap() {
            ServerResponse::RoomList { rooms } => {
                assert_eq!(rooms.len(), 1);
                assert_eq!(rooms[0].net_proto, Some(LEGACY_NET_PROTO));
                assert_ne!(rooms[0].net_proto, Some(crate::proto::lobby::NET_PROTO));
            }
            r => panic!("{:?}", r),
        }
        for line in [&b"{\"CreateRoom\":{\"room_name\":\"a\"}}"[..], b"garbage", b"{\"PollRoom\":{}}"] {
            match serde_json::from_str::<ServerResponse>(&legacy_refusal(line, "lan")).unwrap() {
                ServerResponse::Error { message } => assert_eq!(message, LEGACY_ERROR),
                r => panic!("{:?}", r),
            }
        }
    }

    #[test]
    fn export_is_label_and_context_separated() {
        let x = random32();
        assert_ne!(export(&x, "voice", b"m1"), export(&x, "voice", b"m2"));
        assert_ne!(export(&x, "voice", b"m1"), export(&x, "spect", b"m1"));
        assert_ne!(export(&x, "voic", b"em1"), export(&x, "voice", b"m1"));
    }
}
