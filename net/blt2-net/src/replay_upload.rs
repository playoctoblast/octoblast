//! 3.7 P-YEREL (docs/v37/P-YEREL.md; B5_PROTOCOL §B.9): a LAN room's host uploads one of its matches to the dedicated
//! server, which stores it beside its own recordings so that everyone can watch it from the Tekrarlar > Sunucu list.
//!
//! - **What is uploaded:** a stored-match file exactly as the server writes one (`BLT2SRP2`, B5_PROTOCOL §B.2 / §B.8): the
//!   spectator lane of one DataSharing session (setup block, association tables, the SPLR set stream, events), sanitised.
//!   The desktop host's own LAN server (`blt2-server --mode lan --replays on`) writes it with the same code as the
//!   dedicated server. The app's local replay file (memory states, save data) is never uploaded.
//! - **What the server checks:** the size (announced and real), the SHA-256 the app announced, then the whole file with the
//!   strict reader [`crate::replay_store::parse_file`] (magic, header, record allowlist and strict decoders, the SPLR stream
//!   from set 0 without a gap, the header's counts and hashes, the trailer). The file then goes through the same
//!   [`crate::replay_store::Store::ingest_upload`] as the server's own captures: sanitised again, the match id and the header
//!   computed by the server (the uploaded header gives only `watch`, `sim`, `end` and newcomers' names), `src` / `by` added.
//!   An upload never replaces or extends a stored match.
//! - **Limits (all stay on with `--abuse off`, like the log uploads):** one upload ≤ the store's per-file cap (8 MiB); the
//!   uploads' share of the store ([`MAX_BYTES_DEFAULT`], [`MAX_FILES_DEFAULT`]; their own oldest go first); per source
//!   ([`SRC_BURST`] per hour, an IPv6 source is its /64) and server-wide ([`GLOBAL_BURST`] per hour) uploads; at most
//!   [`ACTIVE_MAX`] at once ([`ACTIVE_PER_SOURCE`] per source) and [`INFLIGHT_MAX`] bytes announced in all (the parts are kept
//!   in memory until the file is complete); an upload idle for [`IDLE_SECS`] is dropped. A source the lobby exempts
//!   (loopback test harnesses) skips the per-source limits only.
//! - Nothing of the request reaches a path: the stored file is named by the match id the server computed.
//! - **Round points (3.7 Y-LANESIT, YUKLENEN-TEKRAR-NOKTA):** a server that says `upload_points` in its ReplayList takes the
//!   match's round points (`<id>.b5p`, [`crate::replay_points`]) in the same upload: ReplayUpBegin `points` = the length of
//!   the tail after the file (at most [`POINTS_MAX`]); `total` and `sha256` cover both. The tail is parsed strictly
//!   ([`crate::replay_points::parse`]: every record, every container header, the trailer), its match id must be the id the
//!   server computed for the file and every point must be of the file's session; then it is stored beside the newly stored
//!   file (never beside an existing one). A tail that fails a check is dropped and the file is stored alone (ReplayUpDone
//!   `points` false): the points are an extra, never a reason to lose the match.

use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::{Arc, Mutex};

use sha2::{Digest, Sha256};

use crate::replay_store::{capture_of_upload, parse_file, Outcome, Refuse, Store, UploadMeta, SRC_LAN, SRC_PARTY};
use crate::util::{bucket_take, hex};

/// Bytes of one ReplayUpPart's data (sent as hex inside [`LINE_CAP`]).
pub const PART_MAX: usize = 16 * 1024;
/// The lobby's request-line cap for a ReplayUpPart.
pub const LINE_CAP: usize = 2 * PART_MAX + 1024;
/// The smallest file worth reading (a header line, one record, the trailer).
pub const MIN_UPLOAD: u64 = 64;
/// The uploads' share of the store (`--replay-upload-max-mb`, `--replay-upload-max-files`).
pub const MAX_BYTES_DEFAULT: u64 = 512 << 20;
pub const MAX_FILES_DEFAULT: usize = 2000;
/// Uploads per source (IPv4 address or IPv6 /64) per hour, and server-wide per hour.
pub const SRC_BURST: f64 = 10.0;
pub const GLOBAL_BURST: f64 = 60.0;
/// Uploads running at once, per source, and the bytes they may announce together (kept in memory).
pub const ACTIVE_MAX: usize = 4;
pub const ACTIVE_PER_SOURCE: usize = 2;
pub const INFLIGHT_MAX: u64 = 16 << 20;
/// An upload without a part for this long is dropped.
pub const IDLE_SECS: u64 = 120;
/// Entries of the per-source rate table (a full table refuses a new key after forgetting the refilled ones).
pub const TABLE_MAX: usize = 4096;
/// The uploader's name (characters, after cleaning).
pub const BY_MAX: usize = crate::lobby::PLAYER_NAME_CAP;
/// The uploader's name as sent (bytes, before cleaning): longer is REPLAY_UP_BAD.
pub const BY_RAW_MAX: usize = 256;
/// 3.7 Y-LANESIT: the round points one upload may carry after its file (the store's per-file cap again: a 24-round match's
/// points are ~6 MB; a longer one goes up without them, its file alone). The file and its points together stay within
/// [`INFLIGHT_MAX`].
pub const POINTS_MAX: u64 = 8 << 20;

/// Why a request was refused (the lobby maps each to a `REPLAY_UP_*` code).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum UpErr {
    Bad,
    TooBig,
    Limit,
    Busy,
    Invalid,
}

#[derive(Clone, Debug)]
pub struct UploadConfig {
    pub max_one: u64,
    pub max_bytes: u64,
    pub max_files: usize,
    pub active_max: usize,
    pub active_per_source: usize,
    pub inflight_max: u64,
    pub idle_secs: u64,
    pub src_burst: f64,
    pub global_burst: f64,
    /// 3.7 Y-LANESIT: an upload may carry the match's round points (ReplayList `upload_points`); on here, blt2-server sets it
    /// from `--replay-points` (a server that keeps its own recordings' points takes an upload's too)
    pub points: bool,
}

impl UploadConfig {
    pub fn new(store_file_max: u64, store_max_bytes: u64) -> Self {
        UploadConfig {
            max_one: store_file_max,
            max_bytes: MAX_BYTES_DEFAULT.min(store_max_bytes),
            max_files: MAX_FILES_DEFAULT,
            active_max: ACTIVE_MAX,
            active_per_source: ACTIVE_PER_SOURCE,
            inflight_max: INFLIGHT_MAX,
            idle_secs: IDLE_SECS,
            src_burst: SRC_BURST,
            global_burst: GLOBAL_BURST,
            points: true,
        }
    }
}

struct Up {
    src: Option<IpAddr>,
    total: u64,
    /// 3.7 Y-LANESIT: the bytes of round points at the end (0 = none)
    points: u64,
    want: [u8; 32],
    meta: UploadMeta,
    buf: Vec<u8>,
    last_ms: u64,
}

#[derive(Default)]
struct Inner {
    active: HashMap<String, Up>,
    src: HashMap<IpAddr, (f64, u64)>,
    global: (f64, u64),
}

/// Counters (tests and the server's stats line).
#[derive(Default, Debug, Clone, PartialEq, Eq)]
pub struct UpCounters {
    pub begun: u64,
    pub stored: u64,
    /// 3.7 Y-LANESIT: round points stored with their file, and points that came but were not kept (a check, no room)
    pub points_stored: u64,
    pub points_dropped: u64,
    pub exists: u64,
    pub refused: u64,
    pub invalid: u64,
    pub expired: u64,
}

pub enum PartOut {
    Ack(u64),
    /// the match id (64 hex), whether it is new on the server and (3.7 Y-LANESIT) whether its round points were kept
    Done { id: String, stored: bool, points: bool },
}

pub struct Uploads {
    pub cfg: UploadConfig,
    store: Arc<Store>,
    inner: Mutex<Inner>,
    counters: Mutex<UpCounters>,
}

impl std::fmt::Debug for Uploads {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "replay_upload::Uploads {{ active: {} }}", self.active())
    }
}

fn hex_ok(s: &str, n: usize) -> bool {
    s.len() == n && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn unhex_strict(s: &str) -> Option<Vec<u8>> {
    if s.len() % 2 != 0 || !s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b)) {
        return None;
    }
    crate::util::unhex(s)
}

fn random_hex(n_bytes: usize) -> String {
    let mut b = vec![0u8; n_bytes];
    crate::util::os_random(&mut b);
    hex(&b)
}

impl Uploads {
    pub fn new(store: Arc<Store>, cfg: UploadConfig) -> Arc<Uploads> {
        Arc::new(Uploads { cfg, store, inner: Mutex::new(Inner::default()), counters: Mutex::new(UpCounters::default()) })
    }

    pub fn store(&self) -> &Arc<Store> {
        &self.store
    }

    pub fn active(&self) -> usize {
        self.inner.lock().map_or(0, |g| g.active.len())
    }

    pub fn counters(&self) -> UpCounters {
        self.counters.lock().map(|c| c.clone()).unwrap_or_default()
    }

    fn count(&self, f: impl FnOnce(&mut UpCounters)) {
        if let Ok(mut c) = self.counters.lock() {
            f(&mut c);
        }
    }

    fn expire(&self, g: &mut Inner, now_ms: u64) {
        let idle = self.cfg.idle_secs.saturating_mul(1000);
        let before = g.active.len();
        g.active.retain(|_, u| now_ms.saturating_sub(u.last_ms) <= idle);
        let gone = (before - g.active.len()) as u64;
        if gone > 0 {
            self.count(|c| c.expired += gone);
        }
    }

    fn peek_take(table: &mut HashMap<IpAddr, (f64, u64)>, key: &IpAddr, now_us: u64, burst: f64) -> Option<(f64, u64)> {
        if table.len() >= TABLE_MAX && !table.contains_key(key) {
            table.retain(|_, b| b.0 + (now_us.saturating_sub(b.1) as f64 / 1e6) * (burst / 3600.0) < burst);
            if table.len() >= TABLE_MAX {
                return None;
            }
        }
        let mut b = table.get(key).copied().unwrap_or((0.0, 0));
        bucket_take(&mut b, now_us, burst, burst / 3600.0).then_some(b)
    }

    /// The most bytes one upload may have: the file, and (3.7 Y-LANESIT) with `points` its round points too (ReplayUpReady).
    pub fn max_upload(&self, points: bool) -> u64 {
        (self.cfg.max_one + if points && self.cfg.points { POINTS_MAX } else { 0 }).min(self.cfg.max_bytes)
    }

    /// ReplayUpBegin. `src` = the connection's rate-limit key (None = exempt). Returns the upload id (32 hex).
    pub fn begin(&self, total: u64, sha256: &str, src_kind: &str, by: &str, src: Option<IpAddr>, now_ms: u64) -> Result<String, UpErr> {
        self.begin_with_points(total, 0, sha256, src_kind, by, src, now_ms)
    }

    /// [`Uploads::begin`] with (3.7 Y-LANESIT) `points` bytes of round points after the file (0 = none; only on a server with
    /// `cfg.points`).
    #[allow(clippy::too_many_arguments)]
    pub fn begin_with_points(
        &self,
        total: u64,
        points: u64,
        sha256: &str,
        src_kind: &str,
        by: &str,
        src: Option<IpAddr>,
        now_ms: u64,
    ) -> Result<String, UpErr> {
        let refuse = |e: UpErr| {
            self.count(|c| c.refused += 1);
            Err(e)
        };
        if total < MIN_UPLOAD || !hex_ok(sha256, 64) || !(src_kind == SRC_LAN || src_kind == SRC_PARTY) || by.len() > BY_RAW_MAX {
            return refuse(UpErr::Bad);
        }
        // 3.7 Y-LANESIT: points only where taken, never the whole upload, the file still at least MIN_UPLOAD
        if points > 0 && (!self.cfg.points || points >= total || total - points < MIN_UPLOAD) {
            return refuse(UpErr::Bad);
        }
        if total - points > self.cfg.max_one || points > POINTS_MAX || total > self.cfg.max_bytes {
            return refuse(UpErr::TooBig);
        }
        let mut want = [0u8; 32];
        want.copy_from_slice(&unhex_strict(sha256).ok_or(UpErr::Bad)?);
        let meta = UploadMeta {
            src: src_kind.to_string(),
            by: crate::event_store::clean_name(by).chars().take(BY_MAX).collect(),
        };
        let now_us = now_ms.saturating_mul(1000);
        let mut g = self.inner.lock().map_err(|_| UpErr::Busy)?;
        self.expire(&mut g, now_ms);
        let inflight: u64 = g.active.values().map(|u| u.total).sum();
        if g.active.len() >= self.cfg.active_max || inflight + total > self.cfg.inflight_max {
            drop(g);
            return refuse(UpErr::Busy);
        }
        if let Some(k) = src {
            if g.active.values().filter(|u| u.src == Some(k)).count() >= self.cfg.active_per_source {
                drop(g);
                return refuse(UpErr::Busy);
            }
        }
        // the server-wide bucket binds everybody; a refused source still costs it (a flood cannot probe for free)
        if !bucket_take(&mut g.global, now_us, self.cfg.global_burst, self.cfg.global_burst / 3600.0) {
            drop(g);
            return refuse(UpErr::Limit);
        }
        if let Some(k) = src {
            let Some(b) = Self::peek_take(&mut g.src, &k, now_us, self.cfg.src_burst) else {
                drop(g);
                return refuse(UpErr::Limit);
            };
            g.src.insert(k, b);
        }
        let up = random_hex(16);
        g.active.insert(up.clone(), Up { src, total, points, want, meta, buf: Vec::new(), last_ms: now_ms });
        drop(g);
        self.count(|c| c.begun += 1);
        Ok(up)
    }

    /// ReplayUpPart. Ok(Ack(next)) while parts are missing, Ok(Done) after the last one stored the match. An offset below
    /// what the server has is a resent part: nothing is taken and the answer says where to go on.
    pub fn part(&self, up: &str, offset: u64, data_hex: &str, now_ms: u64) -> Result<PartOut, UpErr> {
        if !hex_ok(up, 32) || data_hex.len() > 2 * PART_MAX {
            return Err(UpErr::Bad);
        }
        let data = unhex_strict(data_hex).ok_or(UpErr::Bad)?;
        if data.is_empty() {
            return Err(UpErr::Bad);
        }
        let done = {
            let mut g = self.inner.lock().map_err(|_| UpErr::Busy)?;
            self.expire(&mut g, now_ms);
            let Some(u) = g.active.get_mut(up) else { return Err(UpErr::Bad) };
            u.last_ms = now_ms;
            let got = u.buf.len() as u64;
            if offset < got {
                return Ok(PartOut::Ack(got));
            }
            if offset != got || got + data.len() as u64 > u.total {
                g.active.remove(up);
                drop(g);
                self.count(|c| c.refused += 1);
                return Err(UpErr::Bad);
            }
            u.buf.extend_from_slice(&data);
            if (u.buf.len() as u64) < u.total {
                return Ok(PartOut::Ack(u.buf.len() as u64));
            }
            g.active.remove(up).expect("present")
        };
        // complete: the hash, the strict reader, then the store (outside the uploads' lock)
        let got: [u8; 32] = Sha256::digest(&done.buf).into();
        if got != done.want {
            self.count(|c| c.refused += 1);
            return Err(UpErr::Bad);
        }
        let invalid = |this: &Self| {
            this.count(|c| c.invalid += 1);
            Err(UpErr::Invalid)
        };
        // 3.7 Y-LANESIT: the file, then its round points (checked by the store against the id it computes)
        let (file, pts) = done.buf.split_at((done.total - done.points) as usize);
        let Ok(pf) = parse_file(file) else { return invalid(self) };
        let Ok(cap) = capture_of_upload(&pf, file.len()) else { return invalid(self) };
        drop(pf);
        let pts = (!pts.is_empty()).then_some(pts);
        let (out, kept) = self.store.ingest_upload_points(&cap, &done.meta, now_ms / 1000, self.cfg.max_bytes, self.cfg.max_files, pts);
        if pts.is_some() {
            self.count(|c| if kept { c.points_stored += 1 } else { c.points_dropped += 1 });
        }
        match out {
            Outcome::Stored(id) => {
                self.count(|c| c.stored += 1);
                Ok(PartOut::Done { id: hex(&id), stored: true, points: kept })
            }
            Outcome::Exists(id) | Outcome::Conflict(id) | Outcome::Extended(id) => {
                self.count(|c| c.exists += 1);
                Ok(PartOut::Done { id: hex(&id), stored: false, points: false })
            }
            Outcome::Refused(Refuse::TooLarge(_)) => {
                self.count(|c| c.refused += 1);
                Err(UpErr::TooBig)
            }
            Outcome::Refused(_) => invalid(self),
            Outcome::WriteError(_) => Err(UpErr::Busy),
        }
    }
}

// ------------------------------------------------------------------ blt2-server flags

/// `--replay-upload on|off` (off; needs `--replays on` on a dedicated server), `--replay-upload-max-mb N` (512, at most the
/// store's own cap), `--replay-upload-max-files N` (2000). Exits with usage text on a bad combination.
pub fn flags(args: &crate::util::Args, store: Option<&crate::replay_store::StoreConfig>, dedicated: bool) -> Option<UploadConfig> {
    let on = match args.get("--replay-upload").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--replay-upload on|off, not {v}");
            std::process::exit(2);
        }
    };
    let mb: u64 = args.parse("--replay-upload-max-mb", MAX_BYTES_DEFAULT >> 20);
    let files: usize = args.parse("--replay-upload-max-files", MAX_FILES_DEFAULT);
    if !on {
        return None;
    }
    let Some(sc) = store.filter(|_| dedicated) else {
        eprintln!("--replay-upload on needs --mode dedicated and --replays on");
        std::process::exit(2);
    };
    if mb == 0 || files == 0 {
        eprintln!("--replay-upload-max-mb and --replay-upload-max-files must be at least 1");
        std::process::exit(2);
    }
    let mut c = UploadConfig::new(sc.file_max, sc.max_bytes);
    c.max_bytes = (mb.min(1 << 20) << 20).min(sc.max_bytes);
    c.max_files = files.min(1_000_000);
    Some(c)
}
