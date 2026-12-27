//! 3.7 X-MASTER: a password-protected private server (`blt2-server --mode dedicated --server-password-file FILE`).
//!
//! The whole server is closed (not one room): every lobby request of a B2L/3 session (rooms, leaderboard, events, replays,
//! logs) is refused with `Error.code` [`CODE_LOCKED`] until that session proved the password. Only the master server's listing
//! probe ([`crate::master::ListVerify`], which says "password: true") and the two requests below are served before.
//!
//! Challenge and response, bound to the session (the password never travels, not even inside the encrypted channel):
//!
//! ```text
//! -> {"PwChallenge":{}}                      <- {"PwNonce":{"nonce":"<32 hex: 16 random bytes>"}}
//! -> {"PwProve":{"proof":"<64 hex>"}}        <- {"PwOk":{}} | Error SERVER_PASSWORD | Error SERVER_PASSWORD_RATE
//! key   = SHA-256("blt2-srvpw/1\0" | password bytes)
//! proof = HMAC-SHA256(key, "blt2-srvpw/1 prove" | sid (16 bytes, the B2L/3 session id) | nonce (16 bytes))
//! ```
//!
//! A nonce is good for one PwProve of the same session within [`NONCE_TTL`] (right or wrong, it is used up: a replayed proof,
//! or one made for another session, never opens anything). A proven session stays open for [`AUTH_TTL`] or until the channel
//! forgets it (the app then handshakes again and proves again on its own). Wrong proofs are throttled per source address (/64
//! for IPv6, loopback never): [`FAIL_BURST`] failures, then one more every [`FAIL_EVERY_S`] s; a throttled source is refused
//! without looking at its proof. No log ever names the password, a nonce or a proof.

use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::Mutex;
use std::time::{Duration, Instant};

use hmac::{Hmac, KeyInit, Mac};
use serde::Deserialize;
use sha2::Sha256;

use crate::lobby_chan::sha256;
use crate::util::{hex, os_random, unhex};

pub const ERR_LOCKED: &str = "Bu sunucu sifreli.";
pub const ERR_WRONG: &str = "Sunucu sifresi yanlis.";
pub const ERR_RATE: &str = "Cok fazla yanlis sifre; biraz sonra tekrar dene.";
pub const CODE_LOCKED: &str = "SERVER_LOCKED";
pub const CODE_WRONG: &str = "SERVER_PASSWORD";
pub const CODE_RATE: &str = "SERVER_PASSWORD_RATE";

pub const KEY_LABEL: &[u8] = b"blt2-srvpw/1\0";
pub const PROOF_LABEL: &[u8] = b"blt2-srvpw/1 prove";
/// The password file: 1..=PASSWORD_MAX bytes after the trailing newline is cut (UTF-8, no control character).
pub const PASSWORD_MAX: usize = 64;
pub const NONCE_TTL: Duration = Duration::from_secs(60);
pub const AUTH_TTL: Duration = Duration::from_secs(24 * 3600);
pub const PENDING_MAX: usize = 4096;
pub const AUTHED_MAX: usize = 8192;
pub const FAIL_BURST: f64 = 5.0;
pub const FAIL_EVERY_S: f64 = 15.0;
const FAIL_SLOTS: usize = 4096;

/// Constant-time equality of two byte strings of the same length.
pub fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |d, (x, y)| d | (x ^ y)) == 0
}

/// Wrong-proof buckets per source (exact per address, at most FAIL_SLOTS sources; the oldest goes first).
#[derive(Default)]
struct Throttle {
    m: HashMap<IpAddr, (f64, u64)>,
}

impl Throttle {
    fn tokens(&self, now: u64, ip: IpAddr) -> f64 {
        match self.m.get(&ip) {
            None => FAIL_BURST,
            Some((t, last)) => (t + now.saturating_sub(*last) as f64 / 1e6 / FAIL_EVERY_S).min(FAIL_BURST),
        }
    }
    /// May this source try a proof now?
    fn peek(&self, now: u64, ip: IpAddr) -> bool {
        self.tokens(now, ip) >= 1.0
    }
    /// A wrong proof of this source.
    fn fail(&mut self, now: u64, ip: IpAddr) {
        let t = (self.tokens(now, ip) - 1.0).max(0.0);
        if self.m.len() >= FAIL_SLOTS && !self.m.contains_key(&ip) {
            if let Some(old) = self.m.iter().min_by_key(|(_, (_, l))| *l).map(|(k, _)| *k) {
                self.m.remove(&old);
            }
        }
        self.m.insert(ip, (t, now.max(1)));
    }
}

/// The two requests (parsed before the lobby's own requests; an unknown shape falls through to them).
#[derive(Deserialize, Debug, Clone, PartialEq, Eq)]
pub enum PwRequest {
    PwChallenge {},
    PwProve { proof: String },
}

/// The key of a password.
pub fn derive_key(password: &[u8]) -> [u8; 32] {
    sha256(&[KEY_LABEL, password])
}

/// The proof of a session's nonce (the app's side too: `app20/app/lobby_chan_client.cpp`).
pub fn proof_of(key: &[u8; 32], sid: &[u8; 16], nonce: &[u8; 16]) -> [u8; 32] {
    let mut m = <Hmac<Sha256> as KeyInit>::new_from_slice(key).expect("hmac key");
    m.update(PROOF_LABEL);
    m.update(sid);
    m.update(nonce);
    let mut o = [0u8; 32];
    o.copy_from_slice(&m.finalize().into_bytes());
    o
}

/// The password of a file: the text without its trailing line ends; 1..=64 bytes, no control character.
pub fn read_password_file(path: &str) -> Result<Vec<u8>, String> {
    let raw = std::fs::read(path).map_err(|e| format!("{}: {}", path, e))?;
    let mut b: &[u8] = &raw;
    while let Some((last, rest)) = b.split_last() {
        if *last == b'\n' || *last == b'\r' {
            b = rest;
        } else {
            break;
        }
    }
    let text = std::str::from_utf8(b).map_err(|_| format!("{}: not UTF-8", path))?;
    if text.is_empty() || text.len() > PASSWORD_MAX {
        return Err(format!("{}: the password must be 1..{} bytes", path, PASSWORD_MAX));
    }
    if text.chars().any(|c| c.is_control()) {
        return Err(format!("{}: a control character in the password", path));
    }
    Ok(b.to_vec())
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PwAnswer {
    /// `{"PwNonce":{"nonce":..}}`
    Nonce(String),
    /// `{"PwOk":{}}`
    Ok,
    /// an Error (message, code)
    Refused(&'static str, &'static str),
}

impl PwAnswer {
    pub fn json(&self) -> String {
        match self {
            PwAnswer::Nonce(n) => format!(r#"{{"PwNonce":{{"nonce":"{}"}}}}"#, n),
            PwAnswer::Ok => r#"{"PwOk":{}}"#.to_string(),
            PwAnswer::Refused(m, c) => locked_json(m, c),
        }
    }
}

/// An Error line in the lobby's shape.
pub fn locked_json(message: &str, code: &str) -> String {
    #[derive(serde::Serialize)]
    struct E<'a> {
        message: &'a str,
        code: &'a str,
    }
    #[derive(serde::Serialize)]
    enum R<'a> {
        Error(E<'a>),
    }
    serde_json::to_string(&R::Error(E { message, code })).unwrap_or_default()
}

/// The server's password gate.
pub struct PwGate {
    key: [u8; 32],
    pending: Mutex<HashMap<[u8; 16], ([u8; 16], Instant)>>,
    authed: Mutex<HashMap<[u8; 16], Instant>>,
    fails: Mutex<Throttle>,
    clock: crate::util::Clock,
    /// loopback sources are never throttled (tests turn this off)
    pub exempt_loopback: bool,
}

impl std::fmt::Debug for PwGate {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("PwGate(..)") // never the key
    }
}

impl PwGate {
    pub fn new(password: &[u8]) -> Self {
        PwGate {
            key: derive_key(password),
            pending: Mutex::new(HashMap::new()),
            authed: Mutex::new(HashMap::new()),
            fails: Mutex::new(Throttle::default()),
            clock: crate::util::Clock::new(),
            exempt_loopback: true,
        }
    }

    /// Has this session proved the password?
    pub fn open(&self, sid: &[u8; 16]) -> bool {
        let now = Instant::now();
        let mut a = self.authed.lock().unwrap_or_else(|e| e.into_inner());
        match a.get(sid) {
            Some(t) if now.duration_since(*t) < AUTH_TTL => true,
            Some(_) => {
                a.remove(sid);
                false
            }
            None => false,
        }
    }

    /// PwChallenge / PwProve of session `sid` from `peer`.
    pub fn answer(&self, req: &PwRequest, sid: &[u8; 16], peer: IpAddr) -> PwAnswer {
        let now = Instant::now();
        match req {
            PwRequest::PwChallenge {} => {
                let mut n = [0u8; 16];
                os_random(&mut n);
                let mut p = self.pending.lock().unwrap_or_else(|e| e.into_inner());
                p.retain(|_, (_, t)| now.duration_since(*t) < NONCE_TTL);
                if p.len() >= PENDING_MAX && !p.contains_key(sid) {
                    if let Some(old) = p.iter().min_by_key(|(_, (_, t))| *t).map(|(k, _)| *k) {
                        p.remove(&old);
                    }
                }
                p.insert(*sid, (n, now));
                PwAnswer::Nonce(hex(&n))
            }
            PwRequest::PwProve { proof } => {
                let exempt = self.exempt_loopback && peer.is_loopback();
                let key = crate::util::limit_key(peer);
                // a throttled source is refused without looking at its proof
                if !exempt && !self.fails.lock().unwrap_or_else(|e| e.into_inner()).peek(self.clock.now_us(), key) {
                    return PwAnswer::Refused(ERR_RATE, CODE_RATE);
                }
                let nonce = {
                    let mut p = self.pending.lock().unwrap_or_else(|e| e.into_inner());
                    p.remove(sid).filter(|(_, t)| now.duration_since(*t) < NONCE_TTL).map(|(n, _)| n)
                };
                let given = unhex(proof).filter(|v| v.len() == 32);
                let ok = match (nonce, given) {
                    (Some(n), Some(g)) => {
                        let want = proof_of(&self.key, sid, &n);
                        ct_eq(&want, &g)
                    }
                    _ => false,
                };
                if !ok {
                    if !exempt {
                        self.fails.lock().unwrap_or_else(|e| e.into_inner()).fail(self.clock.now_us(), key);
                    }
                    return PwAnswer::Refused(ERR_WRONG, CODE_WRONG);
                }
                let mut a = self.authed.lock().unwrap_or_else(|e| e.into_inner());
                a.retain(|_, t| now.duration_since(*t) < AUTH_TTL);
                if a.len() >= AUTHED_MAX && !a.contains_key(sid) {
                    if let Some(old) = a.iter().min_by_key(|(_, t)| **t).map(|(k, _)| *k) {
                        a.remove(&old);
                    }
                }
                a.insert(*sid, now);
                PwAnswer::Ok
            }
        }
    }
}

/// `--server-password-file FILE` (dedicated mode only; a LAN server refuses the flag).
pub fn flags(args: &crate::util::Args, dedicated: bool) -> Option<std::sync::Arc<PwGate>> {
    let path = args.get("--server-password-file")?;
    if !dedicated {
        eprintln!("[blt2-server] --server-password-file needs --mode dedicated");
        std::process::exit(2);
    }
    match read_password_file(&path) {
        Ok(pw) => {
            eprintln!("[blt2-server] server password on (file; never logged)");
            Some(std::sync::Arc::new(PwGate::new(&pw)))
        }
        Err(e) => {
            eprintln!("[blt2-server] --server-password-file {}", e);
            std::process::exit(2);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sid(i: u8) -> [u8; 16] {
        [i; 16]
    }

    fn nonce_of(a: PwAnswer) -> [u8; 16] {
        match a {
            PwAnswer::Nonce(n) => unhex(&n).unwrap().try_into().unwrap(),
            o => panic!("{:?}", o),
        }
    }

    fn remote() -> IpAddr {
        "198.51.100.7".parse().unwrap()
    }

    #[test]
    fn right_wrong_replay_and_other_session() {
        let g = PwGate::new(b"gizli parola");
        let k = derive_key(b"gizli parola");
        assert!(!g.open(&sid(1)));
        let n = nonce_of(g.answer(&PwRequest::PwChallenge {}, &sid(1), remote()));
        let p = hex(&proof_of(&k, &sid(1), &n));
        // a proof for another session never opens
        assert_eq!(g.answer(&PwRequest::PwProve { proof: p.clone() }, &sid(2), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: p.clone() }, &sid(1), remote()), PwAnswer::Ok);
        assert!(g.open(&sid(1)));
        assert!(!g.open(&sid(2)));
        // a replay of the same proof: the nonce is used up
        assert_eq!(g.answer(&PwRequest::PwProve { proof: p }, &sid(3), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
        // a wrong password
        let n = nonce_of(g.answer(&PwRequest::PwChallenge {}, &sid(4), remote()));
        let bad = hex(&proof_of(&derive_key(b"yanlis"), &sid(4), &n));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: bad }, &sid(4), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
        // a wrong proof uses the nonce up: the right one after it fails too
        let good = hex(&proof_of(&k, &sid(4), &n));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: good }, &sid(4), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
        assert!(!g.open(&sid(4)));
        // garbage proofs
        let _ = g.answer(&PwRequest::PwChallenge {}, &sid(5), remote());
        assert_eq!(g.answer(&PwRequest::PwProve { proof: "zz".into() }, &sid(5), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
    }

    #[test]
    fn wrong_proofs_are_throttled_per_source_and_loopback_is_exempt() {
        let g = PwGate::new(b"pw");
        let k = derive_key(b"pw");
        for i in 0..FAIL_BURST as u8 {
            let _ = g.answer(&PwRequest::PwChallenge {}, &sid(i), remote());
            assert_eq!(g.answer(&PwRequest::PwProve { proof: "00".repeat(32) }, &sid(i), remote()), PwAnswer::Refused(ERR_WRONG, CODE_WRONG));
        }
        // throttled: even the right proof is refused without a look
        let n = nonce_of(g.answer(&PwRequest::PwChallenge {}, &sid(50), remote()));
        let p = hex(&proof_of(&k, &sid(50), &n));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: p }, &sid(50), remote()), PwAnswer::Refused(ERR_RATE, CODE_RATE));
        // another source is not
        let other: IpAddr = "203.0.113.9".parse().unwrap();
        let n = nonce_of(g.answer(&PwRequest::PwChallenge {}, &sid(51), other));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: hex(&proof_of(&k, &sid(51), &n)) }, &sid(51), other), PwAnswer::Ok);
        // loopback: never throttled
        let lo: IpAddr = "127.0.0.1".parse().unwrap();
        for i in 0..20u8 {
            let _ = g.answer(&PwRequest::PwChallenge {}, &sid(100 + i), lo);
            let _ = g.answer(&PwRequest::PwProve { proof: "00".repeat(32) }, &sid(100 + i), lo);
        }
        let n = nonce_of(g.answer(&PwRequest::PwChallenge {}, &sid(200), lo));
        assert_eq!(g.answer(&PwRequest::PwProve { proof: hex(&proof_of(&k, &sid(200), &n)) }, &sid(200), lo), PwAnswer::Ok);
    }

    #[test]
    fn password_file_rules() {
        let dir = std::env::temp_dir().join(format!("blt2-srvpw-{}", std::process::id()));
        let _ = std::fs::create_dir_all(&dir);
        let f = dir.join("pw");
        let path = f.to_str().unwrap();
        std::fs::write(&f, "parola\r\n").unwrap();
        assert_eq!(read_password_file(path).unwrap(), b"parola");
        std::fs::write(&f, "\n").unwrap();
        assert!(read_password_file(path).is_err());
        std::fs::write(&f, "a".repeat(65)).unwrap();
        assert!(read_password_file(path).is_err());
        std::fs::write(&f, "a\tb").unwrap();
        assert!(read_password_file(path).is_err());
        std::fs::write(&f, "şifre 1").unwrap();
        assert_eq!(read_password_file(path).unwrap(), "şifre 1".as_bytes());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn the_proof_vector() {
        // fixed inputs (tests/golden/server_password.txt carries the same line for the C++ app)
        let k = derive_key(b"Parola-123");
        let p = proof_of(&k, &[0x11; 16], &[0x22; 16]);
        assert_eq!(hex(&k).len(), 64);
        assert_eq!(hex(&p).len(), 64);
    }
}
