//! 3.6 H-GUNLUK-YUKLE (docs/v36/H-GUNLUK-YUKLE.md): a player uploads its own app log to the dedicated server, so the owner can read a
//! game night's logs next to the server's replays and event log.
//!
//! - **What is stored:** one zstd file per upload, exactly the bytes the app sent (the device already stripped home paths, user and
//!   device names, local addresses, MACs and tickets; the server never opens the file: it checks the size, the SHA-256 the app announced
//!   and the zstd magic number), and a small JSON beside it (`<unix>-<id8>.json`) with what the server knows: when, the player name and
//!   lobby room the app named, the OS and build, the span of the log's own time stamps, what the device stripped (counts) and the ids of
//!   the stored server replays of the same time. Nothing in it is an address, a token or a device key (a short hash of the app's
//!   per-installation id keys the per-device limit).
//! - **Who can read it:** nobody over the network. There is no list, no download and no delete request; the files are written with mode
//!   0600 inside a 0700 folder of the server's own user (`StateDirectory`); the owner reads them over SSH (`tools/logs_fetch.sh`). File names
//!   are built from the server's own random id and clock, never from client text, so no request field reaches a path.
//! - **Limits (all stay on with `--abuse off`):** per upload [`MAX_UPLOAD`] bytes compressed; per source address ([`SRC_BURST`] per hour, an
//!   IPv6 source is its /64), per device ([`DEV_BURST`] per hour) and server-wide ([`GLOBAL_BURST`] per hour) uploads; at most
//!   [`ACTIVE_MAX`] uploads running at once ([`ACTIVE_PER_SOURCE`] per source), each idle for at most [`IDLE_SECS`] seconds; a disk quota
//!   (`--log-max-mb`, default [`MAX_BYTES_DEFAULT`] >> 20 MiB) with oldest-first eviction, a file-count cap and an age cap (like the
//!   replay store's `max_bytes`, `max_files`, `max_age_days`). An upload in flight reserves its announced size, so the quota holds while
//!   parts arrive; it is written to `tmp/` and renamed into place only when complete and verified.
//! - **Crash safety:** a finished upload is the pair `<name>.zst` + `<name>.json`, written to `tmp/`, synced, renamed (the zst first, the
//!   json last: a pair without its json is not listed) and the folder synced. Leftovers in `tmp/` are removed at start. Files that do
//!   not match the store's own name pattern are never listed, counted or removed.

use std::collections::{BTreeMap, HashMap};
use std::fs;
use std::io::{self, Write};
use std::net::IpAddr;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use serde::Serialize;
use sha2::{Digest, Sha256};

use crate::event_store::{clean_name, unix_now_ms};
use crate::util::{bucket_take, hex};

// ------------------------------------------------------------------ the bounds

/// Bytes of one LogPart's data (sent as hex: 32 KiB of text, inside [`LINE_CAP`]).
pub const PART_MAX: usize = 16 * 1024;
/// The lobby's request-line cap for a LogPart (the other requests keep the lobby's own 4096): the hex data plus the JSON around it.
pub const LINE_CAP: usize = 2 * PART_MAX + 1024;
/// One upload, compressed (the app shrinks its log tail until it fits; the owner-visible limit in `LogReady.max_bytes`).
pub const MAX_UPLOAD: u64 = 4 << 20;
/// Uploads per source (IPv4 address or IPv6 /64) per hour: eight friends behind one home router may all upload after a night.
pub const SRC_BURST: f64 = 12.0;
/// Uploads per device (the hash of the app's installation key) per hour.
pub const DEV_BURST: f64 = 3.0;
/// Uploads the whole server takes per hour.
pub const GLOBAL_BURST: f64 = 60.0;
/// Uploads running at once, and per source.
pub const ACTIVE_MAX: usize = 8;
pub const ACTIVE_PER_SOURCE: usize = 3;
/// An upload with no part for this long is dropped (its reservation and its temporary file go).
pub const IDLE_SECS: u64 = 120;
/// Entries of the per-source and per-device rate tables; a full table refuses a new key (LOG_LIMIT) after dropping the idle ones.
pub const TABLE_MAX: usize = 4096;
/// The disk quota, the file count and the age of the stored uploads (`--log-max-mb`, `--log-max-files`, `--log-days`).
pub const MAX_BYTES_DEFAULT: u64 = 256 << 20;
pub const MAX_FILES_DEFAULT: usize = 2000;
pub const MAX_AGE_DAYS_DEFAULT: u64 = 90;
/// Sanity bounds of the announced (hostile) metadata.
pub const PLAYER_MAX: usize = crate::lobby::PLAYER_NAME_CAP;
pub const ROOM_MAX: usize = 32;
pub const BUILD_MAX: usize = 40;
pub const OS_NAMES: [&str; 8] = ["macos", "windows", "linux", "android", "ios", "switch", "ps4", "other"];
pub const STRIP_KINDS_MAX: usize = 16;
pub const STRIP_KEY_MAX: usize = 16;
pub const FILES_MAX: usize = 8;
pub const FILE_NAME_MAX: usize = 32;
pub const RAW_MAX: u64 = 1 << 36;
/// Server replay ids a stored upload names (`matches`).
pub const MATCHES_MAX: usize = 6;
/// The zstd frame's magic number (RFC 8878), first four bytes of every upload.
pub const ZSTD_MAGIC: [u8; 4] = [0x28, 0xB5, 0x2F, 0xFD];
/// File name suffixes (`<unix>-<8 hex>.zst` / `.json`).
pub const SUFFIX_DATA: &str = ".zst";
pub const SUFFIX_META: &str = ".json";

/// Why a request was refused (the lobby maps each to a `LOG_*` code).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LogErr {
    Bad,
    TooBig,
    Limit,
    Full,
    Busy,
}

// ------------------------------------------------------------------ the store

pub struct LogsConfig {
    pub dir: PathBuf,
    pub max_bytes: u64,
    pub max_files: usize,
    pub max_age_days: u64,
    pub max_one: u64,
    pub active_max: usize,
    pub active_per_source: usize,
    pub idle_secs: u64,
    pub src_burst: f64,
    pub dev_burst: f64,
    pub global_burst: f64,
    /// fsync the file and the folder (always on in the server; the many-upload tests turn it off)
    pub fsync: bool,
    /// one stderr line per stored upload (`[logs] stored <id> bytes=N`: no names, no addresses)
    pub log: bool,
}

impl LogsConfig {
    pub fn new(dir: PathBuf) -> Self {
        LogsConfig {
            dir,
            max_bytes: MAX_BYTES_DEFAULT,
            max_files: MAX_FILES_DEFAULT,
            max_age_days: MAX_AGE_DAYS_DEFAULT,
            max_one: MAX_UPLOAD,
            active_max: ACTIVE_MAX,
            active_per_source: ACTIVE_PER_SOURCE,
            idle_secs: IDLE_SECS,
            src_burst: SRC_BURST,
            dev_burst: DEV_BURST,
            global_burst: GLOBAL_BURST,
            fsync: true,
            log: false,
        }
    }
}

/// What the app announced in LogBegin, after the store cleaned it.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize)]
pub struct Meta {
    pub player: String,
    pub room: String,
    pub os: String,
    pub build: String,
    /// the app's room identity (16 hex) or ""
    pub net: String,
    pub raw: u64,
    pub t0: u64,
    pub t1: u64,
    pub strip: BTreeMap<String, u32>,
    pub files: Vec<String>,
}

/// The announced fields of a LogBegin (hostile input; [`LogStore::begin`] checks and cleans them).
pub struct BeginReq<'a> {
    pub total: u64,
    pub sha256: &'a str,
    pub raw: u64,
    pub player: &'a str,
    pub room: &'a str,
    pub dev: &'a str,
    pub os: &'a str,
    pub build: &'a str,
    pub net: &'a str,
    pub t0: u64,
    pub t1: u64,
    pub strip: &'a BTreeMap<String, u32>,
    pub files: &'a [String],
}

/// One stored upload's record for the evlog (`log_upload`; the main loop writes it).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LogEvent {
    pub t_ms: u64,
    pub room: String,
    pub player: String,
    pub id: String,
    pub bytes: u64,
    pub os: String,
}

struct Session {
    path: PathBuf,
    file: fs::File,
    total: u64,
    got: u64,
    hasher: Sha256,
    want: [u8; 32],
    magic: [u8; 4],
    meta: Meta,
    dev8: String,
    src: Option<IpAddr>,
    last_ms: u64,
}

struct Entry {
    bytes: u64,
}

#[derive(Default)]
struct Inner {
    sessions: HashMap<String, Session>,
    /// stored uploads, oldest first: (unix seconds, 8 hex) -> size of the pair
    files: BTreeMap<(u64, String), Entry>,
    used: u64,
    reserved: u64,
    src: HashMap<IpAddr, (f64, u64)>,
    dev: HashMap<String, (f64, u64)>,
    global: (f64, u64),
    events: Vec<LogEvent>,
    stored: u64,
    refused: u64,
    evicted: u64,
}

pub struct LogStore {
    pub cfg: LogsConfig,
    inner: Mutex<Inner>,
}

fn hex_ok(s: &str, n: usize) -> bool {
    s.len() == n && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

fn unhex_strict(s: &str) -> Option<Vec<u8>> {
    let b = s.as_bytes();
    if b.len() % 2 != 0 {
        return None;
    }
    let d = |c: u8| match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'a'..=b'f' => Some(c - b'a' + 10),
        b'A'..=b'F' => Some(c - b'A' + 10),
        _ => None,
    };
    let mut out = Vec::with_capacity(b.len() / 2);
    for p in b.chunks(2) {
        out.push(d(p[0])? << 4 | d(p[1])?);
    }
    Some(out)
}

/// A room id as stored: letters, digits, '-' and '_' only, at most [`ROOM_MAX`] (the lobby's own ids are `ODA-007`).
fn clean_room(s: &str) -> String {
    s.chars().filter(|c| c.is_ascii_alphanumeric() || *c == '-' || *c == '_').take(ROOM_MAX).collect()
}

/// A build text as stored: printable ASCII only.
fn clean_build(s: &str) -> String {
    s.chars().filter(|c| (' '..='~').contains(c)).take(BUILD_MAX).collect::<String>().trim().to_string()
}

fn clean_os(s: &str) -> String {
    let s = s.to_ascii_lowercase();
    if OS_NAMES.contains(&s.as_str()) { s } else { "other".to_string() }
}

fn clean_file_name(s: &str) -> String {
    s.chars().filter(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '_')).collect::<String>().trim_start_matches('.').chars().take(FILE_NAME_MAX).collect()
}

/// A file name of the store's own pattern: `<unix seconds, 10 digits>-<8 hex>`; returns the key.
fn parse_stem(stem: &str) -> Option<(u64, String)> {
    let (t, id) = stem.split_once('-')?;
    if t.len() != 10 || !t.bytes().all(|b| b.is_ascii_digit()) || !hex_ok(id, 8) {
        return None;
    }
    Some((t.parse().ok()?, id.to_string()))
}

fn stem_of(key: &(u64, String)) -> String {
    format!("{:010}-{}", key.0, key.1)
}

#[cfg(unix)]
fn private_dir(p: &Path) -> io::Result<()> {
    use std::os::unix::fs::{DirBuilderExt, PermissionsExt};
    if !p.exists() {
        fs::DirBuilder::new().recursive(true).mode(0o700).create(p)?;
    }
    fs::set_permissions(p, fs::Permissions::from_mode(0o700))
}
#[cfg(not(unix))]
fn private_dir(p: &Path) -> io::Result<()> {
    fs::create_dir_all(p)
}

#[cfg(unix)]
fn create_private(p: &Path) -> io::Result<fs::File> {
    use std::os::unix::fs::OpenOptionsExt;
    fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(p)
}
#[cfg(not(unix))]
fn create_private(p: &Path) -> io::Result<fs::File> {
    fs::OpenOptions::new().write(true).create_new(true).open(p)
}

fn sync_dir(p: &Path) {
    #[cfg(unix)]
    if let Ok(d) = fs::File::open(p) {
        let _ = d.sync_all();
    }
    #[cfg(not(unix))]
    let _ = p;
}

fn random_hex(n_bytes: usize) -> String {
    let mut b = vec![0u8; n_bytes];
    crate::util::os_random(&mut b);
    hex(&b)
}

impl std::fmt::Debug for LogStore {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let (n, used, reserved, active) = self.usage();
        write!(f, "log_store::LogStore {{ files: {}, used: {}, reserved: {}, active: {} }}", n, used, reserved, active)
    }
}

impl LogStore {
    /// Opens (creates) the folder, removes the leftovers of an interrupted upload and indexes the stored pairs.
    pub fn open(cfg: LogsConfig) -> io::Result<Arc<LogStore>> {
        private_dir(&cfg.dir)?;
        let tmp = cfg.dir.join("tmp");
        private_dir(&tmp)?;
        if let Ok(rd) = fs::read_dir(&tmp) {
            for e in rd.flatten() {
                if e.file_name().to_string_lossy().ends_with(".part") {
                    let _ = fs::remove_file(e.path());
                }
            }
        }
        let s = Arc::new(LogStore { cfg, inner: Mutex::new(Inner::default()) });
        s.rescan();
        Ok(s)
    }

    /// Reads the folder again (a pair the owner's tool removed leaves the index; used bytes follow).
    pub fn rescan(&self) {
        let mut files: BTreeMap<(u64, String), Entry> = BTreeMap::new();
        if let Ok(rd) = fs::read_dir(&self.cfg.dir) {
            for e in rd.flatten() {
                let name = e.file_name().to_string_lossy().to_string();
                let Some(stem) = name.strip_suffix(SUFFIX_META) else { continue };
                let Some(key) = parse_stem(stem) else { continue };
                let zst = self.cfg.dir.join(format!("{stem}{SUFFIX_DATA}"));
                let (Ok(m), Ok(z)) = (e.metadata(), fs::metadata(&zst)) else { continue };
                if m.is_file() && z.is_file() {
                    files.insert(key, Entry { bytes: m.len() + z.len() });
                }
            }
        }
        if let Ok(mut g) = self.inner.lock() {
            g.used = files.values().map(|e| e.bytes).sum();
            g.files = files;
        }
    }

    fn remove_pair(&self, key: &(u64, String)) {
        let stem = stem_of(key);
        // the json first: a zst without its json is not listed, a json without its zst is not either
        let _ = fs::remove_file(self.cfg.dir.join(format!("{stem}{SUFFIX_META}")));
        let _ = fs::remove_file(self.cfg.dir.join(format!("{stem}{SUFFIX_DATA}")));
    }

    /// Drops the oldest stored pair; false when there is none.
    fn evict_oldest(&self, g: &mut Inner) -> bool {
        let Some(key) = g.files.keys().next().cloned() else { return false };
        if let Some(e) = g.files.remove(&key) {
            g.used = g.used.saturating_sub(e.bytes);
        }
        self.remove_pair(&key);
        g.evicted += 1;
        true
    }

    fn expire_sessions(&self, g: &mut Inner, now_ms: u64) {
        let idle_ms = self.cfg.idle_secs * 1000;
        let dead: Vec<String> = g.sessions.iter().filter(|(_, s)| now_ms.saturating_sub(s.last_ms) > idle_ms).map(|(k, _)| k.clone()).collect();
        for k in dead {
            self.drop_session(g, &k);
        }
    }

    fn drop_session(&self, g: &mut Inner, up: &str) {
        if let Some(s) = g.sessions.remove(up) {
            g.reserved = g.reserved.saturating_sub(s.total);
            drop(s.file);
            let _ = fs::remove_file(&s.path);
        }
    }

    /// The age cap, idle uploads, and the folder's own state. Returns how many stored pairs the age cap removed.
    pub fn sweep(&self, now_ms: u64) -> usize {
        self.rescan();
        let Ok(mut g) = self.inner.lock() else { return 0 };
        self.expire_sessions(&mut g, now_ms);
        let cutoff = (now_ms / 1000).saturating_sub(self.cfg.max_age_days.saturating_mul(86_400));
        let old: Vec<(u64, String)> = g.files.keys().take_while(|k| k.0 < cutoff).cloned().collect();
        for k in &old {
            if let Some(e) = g.files.remove(k) {
                g.used = g.used.saturating_sub(e.bytes);
            }
            self.remove_pair(k);
        }
        g.evicted += old.len() as u64;
        old.len()
    }

    /// One token of `key`'s bucket, WITHOUT committing it: Some(the bucket after the take), or None when it has none (or the table is
    /// full of keys that still carry state: a new key is refused). A table at [`TABLE_MAX`] first forgets the buckets that have refilled
    /// completely.
    fn peek_take<K: std::hash::Hash + Eq + Clone>(table: &mut HashMap<K, (f64, u64)>, key: &K, now_us: u64, burst: f64) -> Option<(f64, u64)> {
        if table.len() >= TABLE_MAX && !table.contains_key(key) {
            table.retain(|_, b| b.0 + (now_us.saturating_sub(b.1) as f64 / 1e6) * (burst / 3600.0) < burst);
            if table.len() >= TABLE_MAX {
                return None;
            }
        }
        let mut b = table.get(key).copied().unwrap_or((0.0, 0));
        bucket_take(&mut b, now_us, burst, burst / 3600.0).then_some(b)
    }

    /// LogBegin. `src` = the connection's rate-limit key (`None` = exempt, loopback test harnesses: the limits that name a source
    /// do not bind, the server-wide ones and every size cap do). Returns the upload id (32 hex).
    pub fn begin(&self, r: &BeginReq, src: Option<IpAddr>, now_ms: u64) -> Result<String, LogErr> {
        let refuse = |g: &mut Inner, e: LogErr| {
            g.refused += 1;
            Err(e)
        };
        if r.total == 0 || !hex_ok(r.sha256, 64) || !hex_ok(r.dev, 32) || r.raw > RAW_MAX {
            return Err(LogErr::Bad);
        }
        if r.total > self.cfg.max_one {
            return Err(LogErr::TooBig);
        }
        let mut want = [0u8; 32];
        want.copy_from_slice(&unhex_strict(r.sha256).ok_or(LogErr::Bad)?);
        let mut strip = BTreeMap::new();
        for (k, v) in r.strip.iter().take(STRIP_KINDS_MAX) {
            let k: String = k.chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_').take(STRIP_KEY_MAX).collect();
            if !k.is_empty() {
                strip.insert(k, (*v).min(1_000_000_000));
            }
        }
        let files: Vec<String> = r.files.iter().take(FILES_MAX).map(|f| clean_file_name(f)).filter(|f| !f.is_empty()).collect();
        let meta = Meta {
            player: clean_name(r.player).chars().take(PLAYER_MAX).collect(),
            room: clean_room(r.room),
            os: clean_os(r.os),
            build: clean_build(r.build),
            net: if hex_ok(r.net, 16) { r.net.to_string() } else { String::new() },
            raw: r.raw,
            t0: r.t0,
            t1: r.t1,
            strip,
            files,
        };
        let now_us = now_ms.saturating_mul(1000);
        let mut g = self.inner.lock().map_err(|_| LogErr::Busy)?;
        self.expire_sessions(&mut g, now_ms);
        if g.sessions.len() >= self.cfg.active_max {
            return refuse(&mut g, LogErr::Busy);
        }
        if let Some(k) = src {
            if g.sessions.values().filter(|s| s.src == Some(k)).count() >= self.cfg.active_per_source {
                return refuse(&mut g, LogErr::Busy);
            }
        }
        // the rate limits, cheapest refusal first; the server-wide bucket binds everybody
        if !bucket_take(&mut g.global, now_us, self.cfg.global_burst, self.cfg.global_burst / 3600.0) {
            return refuse(&mut g, LogErr::Limit);
        }
        if let Some(k) = src {
            // both buckets have a token, or none is charged: a device that is over its own limit does not use up its household's
            let dev_key = r.dev.to_string();
            let sb = Self::peek_take(&mut g.src, &k, now_us, self.cfg.src_burst);
            let db = Self::peek_take(&mut g.dev, &dev_key, now_us, self.cfg.dev_burst);
            let (Some(sb), Some(db)) = (sb, db) else {
                // the server-wide token was taken above; a refused request costs it too (a flood cannot probe for free)
                return refuse(&mut g, LogErr::Limit);
            };
            g.src.insert(k, sb);
            g.dev.insert(dev_key, db);
        }
        // the disk quota: make room for the announced size by dropping the oldest stored uploads
        let need = r.total + 1024; // + the json
        while g.used + g.reserved + need > self.cfg.max_bytes || g.files.len() >= self.cfg.max_files {
            if !self.evict_oldest(&mut g) {
                break;
            }
        }
        if g.used + g.reserved + need > self.cfg.max_bytes {
            return refuse(&mut g, LogErr::Full);
        }
        let up = random_hex(16);
        let path = self.cfg.dir.join("tmp").join(format!("{up}.part"));
        let file = create_private(&path).map_err(|_| LogErr::Busy)?;
        g.reserved += r.total;
        g.sessions.insert(
            up.clone(),
            Session {
                path,
                file,
                total: r.total,
                got: 0,
                hasher: Sha256::new(),
                want,
                magic: [0; 4],
                meta,
                dev8: r.dev[..8].to_string(),
                src,
                last_ms: now_ms,
            },
        );
        Ok(up)
    }

    /// LogPart. Ok(Ack(next)) while parts are missing, Ok(Done) with the last one. An offset below what the server already has is a
    /// resent part (its answer was lost): nothing is written and the answer says where to go on.
    pub fn part(&self, up: &str, offset: u64, data_hex: &str, matches: &dyn Fn(&Meta) -> Vec<String>, now_ms: u64) -> Result<PartOut, LogErr> {
        if !hex_ok(up, 32) || data_hex.len() > 2 * PART_MAX {
            return Err(LogErr::Bad);
        }
        let data = unhex_strict(data_hex).ok_or(LogErr::Bad)?;
        if data.is_empty() {
            return Err(LogErr::Bad);
        }
        let mut g = self.inner.lock().map_err(|_| LogErr::Busy)?;
        self.expire_sessions(&mut g, now_ms);
        enum Step {
            Ack(u64),
            Complete,
            Drop(LogErr),
        }
        let step = {
            let Some(s) = g.sessions.get_mut(up) else { return Err(LogErr::Bad) };
            s.last_ms = now_ms;
            if offset < s.got {
                Step::Ack(s.got)
            } else if offset != s.got || s.got + data.len() as u64 > s.total {
                Step::Drop(LogErr::Bad)
            } else {
                if s.got < 4 {
                    for (i, b) in data.iter().take(4 - s.got as usize).enumerate() {
                        s.magic[s.got as usize + i] = *b;
                    }
                }
                if s.file.write_all(&data).is_err() {
                    Step::Drop(LogErr::Busy)
                } else {
                    s.hasher.update(&data);
                    s.got += data.len() as u64;
                    if s.got < s.total { Step::Ack(s.got) } else { Step::Complete }
                }
            }
        };
        match step {
            Step::Ack(n) => return Ok(PartOut::Ack(n)),
            Step::Drop(e) => {
                self.drop_session(&mut g, up);
                return Err(e);
            }
            Step::Complete => {}
        }
        // complete: verify, then store
        let up_owned = up.to_string();
        let mut s = g.sessions.remove(&up_owned).ok_or(LogErr::Bad)?;
        g.reserved = g.reserved.saturating_sub(s.total);
        let got: [u8; 32] = s.hasher.clone().finalize().into();
        if got != s.want || s.magic != ZSTD_MAGIC {
            let _ = fs::remove_file(&s.path);
            g.refused += 1;
            return Err(LogErr::Bad);
        }
        let _ = s.file.flush();
        if self.cfg.fsync {
            let _ = s.file.sync_all();
        }
        let id8 = up_owned[..8].to_string();
        let t = now_ms / 1000;
        let key = (t, id8.clone());
        let stem = stem_of(&key);
        let near = matches(&s.meta);
        let json = serde_json::json!({
            "v": 1, "id": id8, "received_unix": t, "bytes": s.total, "sha256": hex(&s.want), "raw": s.meta.raw,
            "player": s.meta.player, "room": s.meta.room, "os": s.meta.os, "build": s.meta.build, "net": s.meta.net,
            "t0": s.meta.t0, "t1": s.meta.t1, "strip": s.meta.strip, "files": s.meta.files, "dev": s.dev8,
            "matches": near.iter().take(MATCHES_MAX).collect::<Vec<_>>(),
        });
        let mut json_text = serde_json::to_string_pretty(&json).unwrap_or_default();
        json_text.push('\n');
        let meta_tmp = self.cfg.dir.join("tmp").join(format!("{up_owned}.json.part"));
        let write_meta = || -> io::Result<()> {
            let mut f = create_private(&meta_tmp)?;
            f.write_all(json_text.as_bytes())?;
            if self.cfg.fsync {
                f.sync_all()?;
            }
            Ok(())
        };
        let zst = self.cfg.dir.join(format!("{stem}{SUFFIX_DATA}"));
        let meta_path = self.cfg.dir.join(format!("{stem}{SUFFIX_META}"));
        if write_meta().is_err() || zst.exists() || fs::rename(&s.path, &zst).is_err() {
            let _ = fs::remove_file(&meta_tmp);
            let _ = fs::remove_file(&s.path);
            return Err(LogErr::Busy);
        }
        if fs::rename(&meta_tmp, &meta_path).is_err() {
            let _ = fs::remove_file(&zst);
            let _ = fs::remove_file(&meta_tmp);
            return Err(LogErr::Busy);
        }
        if self.cfg.fsync {
            sync_dir(&self.cfg.dir);
        }
        let size = s.total + json_text.len() as u64;
        g.files.insert(key, Entry { bytes: size });
        g.used += size;
        g.stored += 1;
        // the quota also holds after the fact (a part that was larger than announced cannot exist; the json adds a little)
        while g.used + g.reserved > self.cfg.max_bytes || g.files.len() > self.cfg.max_files {
            if g.files.len() <= 1 || !self.evict_oldest(&mut g) {
                break;
            }
        }
        g.events.push(LogEvent { t_ms: now_ms, room: s.meta.room.clone(), player: s.meta.player.clone(), id: id8.clone(), bytes: s.total, os: s.meta.os.clone() });
        if g.events.len() > 256 {
            g.events.remove(0);
        }
        if self.cfg.log {
            eprintln!("[logs] stored {} bytes={} ({})", id8, s.total, self.counters_line_locked(&g));
        }
        Ok(PartOut::Done { id: id8, bytes: s.total })
    }

    /// The stored uploads' records for the evlog, oldest first (the main loop calls this).
    pub fn take_events(&self) -> Vec<LogEvent> {
        self.inner.lock().map(|mut g| std::mem::take(&mut g.events)).unwrap_or_default()
    }

    fn counters_line_locked(&self, g: &Inner) -> String {
        format!("files={} used={}B reserved={}B active={} stored={} refused={} evicted={}", g.files.len(), g.used, g.reserved, g.sessions.len(), g.stored, g.refused, g.evicted)
    }

    pub fn counters_line(&self) -> String {
        self.inner.lock().map(|g| self.counters_line_locked(&g)).unwrap_or_default()
    }

    /// (stored pairs, bytes used, bytes reserved by uploads in flight, uploads in flight).
    pub fn usage(&self) -> (usize, u64, u64, usize) {
        self.inner.lock().map(|g| (g.files.len(), g.used, g.reserved, g.sessions.len())).unwrap_or((0, 0, 0, 0))
    }
}

/// The answer of a LogPart.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PartOut {
    Ack(u64),
    Done { id: String, bytes: u64 },
}

/// A maintenance thread: the age cap, idle uploads and the folder's own state every minute.
pub fn spawn_maintenance(store: Arc<LogStore>, log: bool) {
    let _ = std::thread::Builder::new().name("blt2-logs".into()).spawn(move || loop {
        std::thread::sleep(std::time::Duration::from_secs(60));
        let n = store.sweep(unix_now_ms());
        if n > 0 && log {
            eprintln!("[logs] swept {} ({})", n, store.counters_line());
        }
    });
}

// ------------------------------------------------------------------ blt2-server flags

/// `--logs on|off` (default off), `--log-dir PATH` (required with on), `--log-days N` (90), `--log-max-mb N` (256), `--log-max-files N`
/// (2000). On needs `--mode dedicated` (a LAN room has no server the owner can reach). Exits with a usage line on a bad combination.
pub fn flags(args: &crate::util::Args, dedicated: bool) -> Option<LogsConfig> {
    let on = match args.get("--logs").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--logs on|off, not {v}");
            std::process::exit(2);
        }
    };
    let dir = args.get("--log-dir");
    let days: u64 = args.parse("--log-days", MAX_AGE_DAYS_DEFAULT);
    let mb: u64 = args.parse("--log-max-mb", MAX_BYTES_DEFAULT >> 20);
    let files: usize = args.parse("--log-max-files", MAX_FILES_DEFAULT);
    if !on {
        return None;
    }
    if !dedicated {
        eprintln!("--logs on needs --mode dedicated (H-GUNLUK-YUKLE: log uploads are a dedicated-server feature)");
        std::process::exit(2);
    }
    let Some(dir) = dir.filter(|d| !d.is_empty()) else {
        eprintln!("--logs on needs --log-dir PATH");
        std::process::exit(2);
    };
    if days == 0 || mb == 0 || files == 0 {
        eprintln!("--log-days, --log-max-mb and --log-max-files must be at least 1");
        std::process::exit(2);
    }
    let mut c = LogsConfig::new(PathBuf::from(dir));
    c.max_age_days = days.min(36_500);
    c.max_bytes = mb.min(1 << 20) << 20;
    c.max_files = files.min(1_000_000);
    c.log = true;
    Some(c)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let p = std::env::temp_dir().join(format!("blt2-logstore-{}-{}", name, std::process::id()));
        let _ = fs::remove_dir_all(&p);
        p
    }

    fn zst_like(n: usize, seed: u8) -> Vec<u8> {
        let mut v = ZSTD_MAGIC.to_vec();
        v.extend((0..n.saturating_sub(4)).map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed)));
        v
    }

    fn sha_hex(b: &[u8]) -> String {
        hex(&Sha256::digest(b))
    }

    fn dev(i: u32) -> String {
        format!("{:032x}", 0xabcd_0000_u128 + i as u128)
    }

    struct Env {
        s: Arc<LogStore>,
    }

    fn env(name: &str, tweak: impl FnOnce(&mut LogsConfig)) -> Env {
        let mut c = LogsConfig::new(scratch(name));
        c.fsync = false;
        tweak(&mut c);
        Env { s: LogStore::open(c).unwrap() }
    }

    fn none(_: &Meta) -> Vec<String> {
        Vec::new()
    }

    /// One whole upload in parts of `part` bytes.
    fn upload(s: &LogStore, data: &[u8], player: &str, devi: u32, src: Option<IpAddr>, now_ms: u64, part: usize) -> Result<PartOut, LogErr> {
        let strip = BTreeMap::new();
        let up = begin(s, data, player, devi, src, now_ms, &strip)?;
        let mut off = 0usize;
        loop {
            let end = (off + part).min(data.len());
            let r = s.part(&up, off as u64, &hex(&data[off..end]), &none, now_ms)?;
            match r {
                PartOut::Ack(n) => off = n as usize,
                done @ PartOut::Done { .. } => return Ok(done),
            }
        }
    }

    fn begin(s: &LogStore, data: &[u8], player: &str, devi: u32, src: Option<IpAddr>, now_ms: u64, strip: &BTreeMap<String, u32>) -> Result<String, LogErr> {
        let sha = sha_hex(data);
        let d = dev(devi);
        let files = vec!["app20.log".to_string()];
        s.begin(
            &BeginReq { total: data.len() as u64, sha256: &sha, raw: data.len() as u64 * 8, player, room: "ODA-005", dev: &d, os: "macos", build: "3.6.0 (2250)", net: "0123456789abcdef", t0: 1_796_000_000, t1: 1_796_003_600, strip, files: &files },
            src,
            now_ms,
        )
    }

    fn ip(i: u32) -> Option<IpAddr> {
        Some(IpAddr::from([198, 51, (i >> 8) as u8, i as u8]))
    }

    const T0: u64 = 1_796_100_000_000;

    #[test]
    fn a_whole_upload_is_stored_as_a_private_pair_named_by_the_server() {
        let e = env("pair", |_| {});
        let data = zst_like(40_000, 1);
        let r = upload(&e.s, &data, "Ali", 1, ip(1), T0, PART_MAX).unwrap();
        let PartOut::Done { id, bytes } = r else { panic!() };
        assert_eq!(bytes, 40_000);
        assert_eq!(id.len(), 8);
        let dir = &e.s.cfg.dir;
        let mut names: Vec<String> = fs::read_dir(dir).unwrap().flatten().map(|x| x.file_name().to_string_lossy().to_string()).filter(|n| n != "tmp").collect();
        names.sort();
        assert_eq!(names, vec![format!("1796100000-{id}.json"), format!("1796100000-{id}.zst")]);
        assert_eq!(fs::read(dir.join(format!("1796100000-{id}.zst"))).unwrap(), data, "the bytes as sent");
        let meta: serde_json::Value = serde_json::from_str(&fs::read_to_string(dir.join(format!("1796100000-{id}.json"))).unwrap()).unwrap();
        assert_eq!(meta["player"], "Ali");
        assert_eq!(meta["room"], "ODA-005");
        assert_eq!(meta["os"], "macos");
        assert_eq!(meta["bytes"], 40_000);
        assert_eq!(meta["dev"].as_str().unwrap().len(), 8);
        assert!(meta.get("src").is_none() && meta.get("ip").is_none(), "no address in the record");
        assert!(fs::read_dir(dir.join("tmp")).unwrap().next().is_none(), "no leftover in tmp");
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = |p: PathBuf| fs::metadata(p).unwrap().permissions().mode() & 0o777;
            assert_eq!(mode(dir.clone()), 0o700, "the folder is private");
            assert_eq!(mode(dir.join("tmp")), 0o700);
            assert_eq!(mode(dir.join(format!("1796100000-{id}.zst"))), 0o600, "the upload is the owner's only");
            assert_eq!(mode(dir.join(format!("1796100000-{id}.json"))), 0o600);
        }
        let evs = e.s.take_events();
        assert_eq!(evs.len(), 1);
        assert_eq!((evs[0].room.as_str(), evs[0].player.as_str(), evs[0].bytes), ("ODA-005", "Ali", 40_000));
        assert!(e.s.take_events().is_empty());
    }

    #[test]
    fn hostile_metadata_is_cleaned_and_never_reaches_a_path() {
        let e = env("meta", |_| {});
        let data = zst_like(100, 2);
        let mut strip = BTreeMap::new();
        for i in 0..40 {
            strip.insert(format!("k{i}/../x"), u32::MAX);
        }
        let sha = sha_hex(&data);
        let d = dev(1);
        let files: Vec<String> = vec!["../../etc/passwd".into(), "a b\u{202e}.log".into(), "".into()];
        let up = e
            .s
            .begin(
                &BeginReq { total: 100, sha256: &sha, raw: 7, player: "  [[Sys\u{1b}[31m]x  ", room: "../../ODA-1\n", dev: &d, os: "TempleOS", build: "3.6\u{1b}[0m \u{202e}x", net: "zz", t0: 1, t1: 2, strip: &strip, files: &files },
                ip(1),
                T0,
            )
            .unwrap();
        let PartOut::Done { id, .. } = e.s.part(&up, 0, &hex(&data), &none, T0).unwrap() else { panic!() };
        let txt = fs::read_to_string(e.s.cfg.dir.join(format!("1796100000-{id}.json"))).unwrap();
        let m: serde_json::Value = serde_json::from_str(&txt).unwrap();
        assert!(!m["player"].as_str().unwrap().contains('\u{1b}') && !m["player"].as_str().unwrap().starts_with('['));
        assert_eq!(m["room"], "ODA-1", "only letters, digits, - and _");
        assert_eq!(m["os"], "other");
        assert_eq!(m["net"], "");
        assert_eq!(m["build"], "3.6[0m x");
        assert_eq!(m["strip"].as_object().unwrap().len(), STRIP_KINDS_MAX);
        assert!(m["strip"].as_object().unwrap().keys().all(|k| k.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')));
        assert_eq!(m["files"], serde_json::json!(["etcpasswd", "ab.log"]));
        let base = e.s.cfg.dir.parent().unwrap();
        assert!(!base.join("passwd").exists() && !base.join("etc").exists() && !e.s.cfg.dir.join("etc").exists(), "nothing was written outside the folder");
    }

    #[test]
    fn bounds_of_one_upload() {
        let e = env("bounds", |c| c.max_one = 10_000);
        let strip = BTreeMap::new();
        let big = zst_like(10_001, 3);
        assert_eq!(begin(&e.s, &big, "A", 1, ip(1), T0, &strip), Err(LogErr::TooBig), "over the per-upload cap");
        let sha = sha_hex(b"x");
        let d = dev(1);
        fn mk<'a>(total: u64, sha: &'a str, d: &'a str, strip: &'a BTreeMap<String, u32>) -> BeginReq<'a> {
            BeginReq { total, sha256: sha, raw: 0, player: "A", room: "", dev: d, os: "", build: "", net: "", t0: 0, t1: 0, strip, files: &[] }
        }
        assert_eq!(e.s.begin(&mk(0, &sha, &d, &strip), ip(1), T0), Err(LogErr::Bad), "empty");
        assert_eq!(e.s.begin(&mk(5, "nothex", &d, &strip), ip(1), T0), Err(LogErr::Bad));
        assert_eq!(e.s.begin(&mk(5, &sha.to_uppercase(), &d, &strip), ip(1), T0), Err(LogErr::Bad), "lower-case hex only");
        assert_eq!(e.s.begin(&mk(5, &sha, "short", &strip), ip(1), T0), Err(LogErr::Bad), "a device id is 32 hex");
        let ok = zst_like(10_000, 3);
        assert!(upload(&e.s, &ok, "A", 1, ip(1), T0, PART_MAX).is_ok(), "exactly the cap is fine");
    }

    #[test]
    fn a_wrong_hash_or_a_non_zstd_file_is_refused_and_leaves_nothing() {
        let e = env("hash", |_| {});
        let strip = BTreeMap::new();
        // wrong hash
        let data = zst_like(500, 4);
        let sha = sha_hex(&zst_like(500, 5));
        let d = dev(1);
        let up = e.s.begin(&BeginReq { total: 500, sha256: &sha, raw: 0, player: "A", room: "", dev: &d, os: "", build: "", net: "", t0: 0, t1: 0, strip: &strip, files: &[] }, ip(1), T0).unwrap();
        assert_eq!(e.s.part(&up, 0, &hex(&data), &none, T0), Err(LogErr::Bad));
        // not a zstd frame (right hash)
        let plain = vec![b'a'; 500];
        assert_eq!(upload(&e.s, &plain, "A", 2, ip(2), T0, PART_MAX), Err(LogErr::Bad));
        let (files, used, reserved, active) = e.s.usage();
        assert_eq!((files, used, reserved, active), (0, 0, 0, 0));
        assert!(fs::read_dir(e.s.cfg.dir.join("tmp")).unwrap().next().is_none());
    }

    #[test]
    fn parts_in_order_resend_and_gaps() {
        let e = env("parts", |_| {});
        let data = zst_like(3000, 6);
        let strip = BTreeMap::new();
        let up = begin(&e.s, &data, "A", 1, ip(1), T0, &strip).unwrap();
        assert_eq!(e.s.part(&up, 0, &hex(&data[..1000]), &none, T0).unwrap(), PartOut::Ack(1000));
        // the answer was lost: the same part again changes nothing and says where to go on
        assert_eq!(e.s.part(&up, 0, &hex(&data[..1000]), &none, T0).unwrap(), PartOut::Ack(1000));
        assert_eq!(e.s.part(&up, 500, &hex(&data[500..1500]), &none, T0).unwrap(), PartOut::Ack(1000));
        assert_eq!(e.s.part(&up, 1000, &hex(&data[1000..2000]), &none, T0).unwrap(), PartOut::Ack(2000));
        // a gap drops the upload
        assert_eq!(e.s.part(&up, 2500, &hex(&data[2500..]), &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.usage().3, 0, "dropped");
        assert_eq!(e.s.part(&up, 2000, &hex(&data[2000..]), &none, T0), Err(LogErr::Bad), "an unknown upload");
        // more than announced drops it too
        let up = begin(&e.s, &data, "A", 2, ip(2), T0, &strip).unwrap();
        assert_eq!(e.s.part(&up, 0, &hex(&zst_like(3001, 6)), &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.usage(), (0, 0, 0, 0));
        // a part above PART_MAX, not hex, odd, empty
        let up = begin(&e.s, &data, "A", 3, ip(3), T0, &strip).unwrap();
        assert_eq!(e.s.part(&up, 0, &"00".repeat(PART_MAX + 1), &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.part(&up, 0, "xyz", &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.part(&up, 0, "abc", &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.part(&up, 0, "", &none, T0), Err(LogErr::Bad));
        assert_eq!(e.s.part("nothex", 0, "00", &none, T0), Err(LogErr::Bad));
    }

    #[test]
    fn rate_limits_per_source_per_device_and_server_wide() {
        // per device: 3 an hour, whatever the source
        let e = env("rate_dev", |_| {});
        for i in 0..3 {
            assert!(upload(&e.s, &zst_like(100, i), "A", 7, ip(10 + i as u32), T0, PART_MAX).is_ok(), "{i}");
        }
        assert_eq!(upload(&e.s, &zst_like(100, 9), "A", 7, ip(20), T0, PART_MAX), Err(LogErr::Limit), "the fourth of one device");
        assert!(upload(&e.s, &zst_like(100, 9), "A", 8, ip(20), T0, PART_MAX).is_ok(), "another device is not affected");
        // the bucket refills: one upload per 20 minutes
        assert!(upload(&e.s, &zst_like(100, 10), "A", 7, ip(21), T0 + 21 * 60_000, PART_MAX).is_ok());
        // per source: 12 an hour (a friends' night behind one router), 13th refused, however many devices
        let e = env("rate_src", |c| c.dev_burst = 100.0);
        for i in 0..12 {
            assert!(upload(&e.s, &zst_like(100, i as u8), "A", i, ip(1), T0, PART_MAX).is_ok(), "{i}");
        }
        assert_eq!(upload(&e.s, &zst_like(100, 99), "A", 99, ip(1), T0, PART_MAX), Err(LogErr::Limit));
        assert!(upload(&e.s, &zst_like(100, 99), "A", 99, ip(2), T0, PART_MAX).is_ok(), "another source");
        // an exempt source (None) skips the per-source and per-device buckets; the server-wide one binds
        let e = env("rate_global", |c| c.global_burst = 5.0);
        for i in 0..5 {
            assert!(upload(&e.s, &zst_like(100, i), "A", 1, None, T0, PART_MAX).is_ok());
        }
        assert_eq!(upload(&e.s, &zst_like(100, 9), "A", 1, None, T0, PART_MAX), Err(LogErr::Limit), "server-wide");
        assert!(upload(&e.s, &zst_like(100, 9), "A", 2, None, T0 + 13 * 60_000, PART_MAX).is_ok(), "refills 5 per hour");
    }

    #[test]
    fn the_rate_tables_are_bounded() {
        let e = env("table", |c| {
            c.src_burst = 1.0;
            c.global_burst = 1e9;
        });
        let strip = BTreeMap::new();
        // more distinct sources than the table holds: the table never grows past TABLE_MAX, and a refused source gets LOG_LIMIT
        let mut refused = 0;
        for i in 0..(TABLE_MAX as u32 + 50) {
            let src = Some(IpAddr::from([10, (i >> 16) as u8, (i >> 8) as u8, i as u8]));
            let data = zst_like(10, 1);
            match begin(&e.s, &data, "A", i, src, T0, &strip) {
                Ok(up) => {
                    // finish it so the active limit does not bind
                    let _ = e.s.part(&up, 0, &hex(&data), &none, T0);
                }
                Err(LogErr::Limit) => refused += 1,
                Err(x) => panic!("{x:?}"),
            }
        }
        assert!(refused >= 50, "a full table refuses new sources ({refused})");
        let g = e.s.inner.lock().unwrap();
        assert!(g.src.len() <= TABLE_MAX && g.dev.len() <= TABLE_MAX);
    }

    #[test]
    fn at_most_active_max_uploads_run_and_idle_ones_expire() {
        let e = env("active", |c| {
            c.active_max = 3;
            c.active_per_source = 2;
            c.src_burst = 1000.0;
            c.dev_burst = 1000.0;
        });
        let strip = BTreeMap::new();
        let data = zst_like(100, 1);
        let a = begin(&e.s, &data, "A", 1, ip(1), T0, &strip).unwrap();
        let _b = begin(&e.s, &data, "A", 2, ip(1), T0, &strip).unwrap();
        assert_eq!(begin(&e.s, &data, "A", 3, ip(1), T0, &strip), Err(LogErr::Busy), "two per source");
        let _c = begin(&e.s, &data, "A", 4, ip(2), T0, &strip).unwrap();
        assert_eq!(begin(&e.s, &data, "A", 5, ip(3), T0, &strip), Err(LogErr::Busy), "three at once");
        assert_eq!(e.s.usage().2, 300, "each reserves its announced size");
        // 121 s later all three are idle: dropped, the reservation and the temporary files go
        assert!(begin(&e.s, &data, "A", 6, ip(3), T0 + 121_000, &strip).is_ok());
        assert_eq!(e.s.usage().3, 1);
        assert_eq!(e.s.part(&a, 0, &hex(&data), &none, T0 + 121_000), Err(LogErr::Bad), "an expired upload is unknown");
        assert_eq!(fs::read_dir(e.s.cfg.dir.join("tmp")).unwrap().count(), 1);
    }

    #[test]
    fn the_disk_quota_evicts_oldest_first_and_counts_reservations() {
        // quota 5000 bytes; every upload is 1000 + its json (~500)
        let e = env("quota", |c| {
            c.max_bytes = 5000;
            c.src_burst = 1000.0;
            c.dev_burst = 1000.0;
        });
        let mut ids = Vec::new();
        for i in 0..8u32 {
            let PartOut::Done { id, .. } = upload(&e.s, &zst_like(1000, i as u8), "A", i, ip(1), T0 + i as u64 * 1000, PART_MAX).unwrap() else { panic!() };
            ids.push(id);
            let (_, used, _, _) = e.s.usage();
            assert!(used <= 5000, "used {used} after {i}");
        }
        let (files, used, _, _) = e.s.usage();
        assert!(files >= 2 && files <= 4, "{files}");
        let names: Vec<String> = fs::read_dir(&e.s.cfg.dir).unwrap().flatten().map(|x| x.file_name().to_string_lossy().to_string()).collect();
        assert!(names.iter().any(|n| n.contains(&ids[7])), "the newest stays");
        assert!(!names.iter().any(|n| n.contains(&ids[0])), "the oldest went first");
        assert_eq!(fs::read_dir(&e.s.cfg.dir).unwrap().flatten().filter(|x| x.file_name() != "tmp").count(), files * 2, "pairs are removed together");
        // an upload bigger than the whole quota is refused, and nothing is evicted for it
        let before = e.s.usage();
        assert_eq!(upload(&e.s, &zst_like(6000, 1), "A", 50, ip(1), T0 + 20_000, PART_MAX), Err(LogErr::Full));
        assert!(e.s.usage().0 <= before.0, "no growth");
        let _ = used;
        // reservations count: two uploads that together exceed the quota cannot both run
        let e = env("quota2", |c| {
            c.max_bytes = 5000;
            c.src_burst = 1000.0;
            c.dev_burst = 1000.0;
        });
        let strip = BTreeMap::new();
        let big = zst_like(3000, 1);
        let _a = begin(&e.s, &big, "A", 1, ip(1), T0, &strip).unwrap();
        assert_eq!(begin(&e.s, &big, "A", 2, ip(2), T0, &strip), Err(LogErr::Full), "3000 + 3000 + json > 5000");
    }

    #[test]
    fn the_file_count_and_the_age_are_capped() {
        let e = env("count", |c| {
            c.max_files = 3;
            c.src_burst = 1000.0;
            c.dev_burst = 1000.0;
        });
        for i in 0..6u32 {
            upload(&e.s, &zst_like(100, i as u8), "A", i, ip(1), T0 + i as u64 * 1000, PART_MAX).unwrap();
        }
        assert_eq!(e.s.usage().0, 3);
        // age: 90 days
        let e = env("age", |c| {
            c.src_burst = 1000.0;
            c.dev_burst = 1000.0;
        });
        upload(&e.s, &zst_like(100, 1), "A", 1, ip(1), T0, PART_MAX).unwrap();
        upload(&e.s, &zst_like(100, 2), "A", 2, ip(1), T0 + 80 * 86_400_000, PART_MAX).unwrap();
        assert_eq!(e.s.sweep(T0 + 85 * 86_400_000), 0);
        assert_eq!(e.s.sweep(T0 + 95 * 86_400_000), 1, "the first is older than 90 days now");
        assert_eq!(e.s.usage().0, 1);
    }

    #[test]
    fn restart_indexes_the_pairs_and_leaves_foreign_files_alone() {
        let e = env("restart", |c| c.max_bytes = 3000);
        let dir = e.s.cfg.dir.clone();
        upload(&e.s, &zst_like(1000, 1), "A", 1, ip(1), T0, PART_MAX).unwrap();
        fs::write(dir.join("README.txt"), "owner's note").unwrap();
        fs::write(dir.join("0000000001-zzzzzzzz.zst"), "x").unwrap();
        fs::write(dir.join("tmp").join("abc.part"), "half").unwrap();
        let mut c = LogsConfig::new(dir.clone());
        c.fsync = false;
        c.max_bytes = 3000;
        let s2 = LogStore::open(c).unwrap();
        assert_eq!(s2.usage().0, 1, "the pair is back");
        assert!(!dir.join("tmp").join("abc.part").exists(), "an interrupted upload's file is removed");
        // fill the quota: foreign files are never counted or removed
        for i in 0..5u32 {
            upload(&s2, &zst_like(1000, 10 + i as u8), "A", 10 + i, ip(1), T0 + (i as u64 + 1) * 1000, PART_MAX).unwrap();
        }
        assert!(dir.join("README.txt").exists());
        assert!(dir.join("0000000001-zzzzzzzz.zst").exists());
        // a pair the owner's tool deleted by hand leaves the index at the next rescan
        let any = fs::read_dir(&dir).unwrap().flatten().find(|x| x.file_name().to_string_lossy().ends_with(".json")).unwrap().path();
        let before = s2.usage().0;
        fs::remove_file(&any).unwrap();
        s2.rescan();
        assert_eq!(s2.usage().0, before - 1);
    }

    #[test]
    fn matches_come_from_the_callback_and_are_capped() {
        let e = env("matches", |_| {});
        let data = zst_like(100, 1);
        let strip = BTreeMap::new();
        let up = begin(&e.s, &data, "Ali", 1, ip(1), T0, &strip).unwrap();
        let many = |m: &Meta| -> Vec<String> {
            assert_eq!(m.player, "Ali");
            (0..20).map(|i| format!("{i:064x}")).collect()
        };
        let PartOut::Done { id, .. } = e.s.part(&up, 0, &hex(&data), &many, T0).unwrap() else { panic!() };
        let m: serde_json::Value = serde_json::from_str(&fs::read_to_string(e.s.cfg.dir.join(format!("1796100000-{id}.json"))).unwrap()).unwrap();
        assert_eq!(m["matches"].as_array().unwrap().len(), MATCHES_MAX);
    }
}
