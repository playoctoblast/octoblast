//! 3.7 W-LIDER (rulings 328-331; docs/v37/W-LIDER.md): the dedicated server's leaderboard store.
//!
//! A row is one player of one device: (device id, name, Party guest or not). The device id is a hash of the installation's random
//! statistics key the app sends in its CreateRoom / JoinRoom ([`dev_id`]); the key itself, an address, a MAC or any hardware
//! identifier is never stored. The same name on two devices is two rows; a device whose app data was deleted starts as a new player.
//! Rows only ever grow from games the lobby counted (`crate::lobby_stats`: a majority of the match's stations sent the same
//! scorecard), so nothing a single app says reaches the table on its own.
//!
//! The device's own choice (ruling 331): a device whose toggle is off has its rows hidden ([`StatsStore::note_device`]); "reset"
//! deletes every row of the device ([`StatsStore::mine`]).
//!
//! Bounds (all stay on with `--abuse off`): at most `max_rows` rows (the least recently played row goes first), at most
//! [`ROWS_PER_DEV_MAX`] rows per device (a new name beyond it is not counted), rows not played for `keep_days` are swept; per-source
//! and server-wide request budgets for the list and for the device's own changes.
//!
//! Disk: `<dir>/stats.json` (one JSON document, written atomically: a temporary file, fsync, rename, folder fsync) by the
//! maintenance thread at most every [`FLUSH_SECS`] s after a change, and once more when the process asks for it ([`StatsStore::flush`]).
//! A torn or foreign file is moved aside (`stats.json.bad-<unix>`) and the table starts empty; a stored row that breaks a bound is
//! dropped (counted).

use std::collections::{BTreeSet, HashMap};
use std::fs;
use std::io::{self, Read, Write};
use std::net::IpAddr;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde::{Deserialize, Serialize};

use crate::proto::lobby::{StatsRowWire, STATS_COLS, STATS_SEAT_COLS, STATS_SORTS};

/// Rows on the server by default (`--stats-max-rows`), and the most a server may hold.
pub const ROWS_MAX_DEFAULT: usize = 20_000;
pub const ROWS_MAX_BOUND: usize = 100_000;
/// Rows of one device (its own name(s) and its Party guests).
pub const ROWS_PER_DEV_MAX: usize = 16;
/// A row not played for this many days is swept (`--stats-days`).
pub const KEEP_DAYS_DEFAULT: u64 = 365;
pub const KEEP_DAYS_BOUND: u64 = 3650;
/// Rows of a StatsList answer (the top), and the asking device's own rows at most (a device has at most ROWS_PER_DEV_MAX).
pub const TOP_ROWS: usize = 100;
/// A stored name / device label at most (characters, after cleaning).
pub const NAME_MAX: usize = crate::lobby::PLAYER_NAME_CAP;
pub const LABEL_MAX: usize = crate::proto::lobby::STATS_LABEL_MAX;
/// StatsList per source: burst and refill per second; on the whole server.
pub const LIST_BURST: f64 = 20.0;
pub const LIST_PER_S: f64 = 0.5;
pub const GLOBAL_LIST_BURST: f64 = 60.0;
pub const GLOBAL_LIST_PER_S: f64 = 10.0;
/// StatsMine per source (a toggle or a reset).
pub const MINE_BURST: f64 = 6.0;
pub const MINE_PER_S: f64 = 0.1;
/// The rows of a StatsList answer in bytes at most (the lobby replaces any answer above its 32 KiB `resp_cap`): the top rows stop
/// early when long names and large numbers would pass it; the device's own rows always come.
pub const ANSWER_BUDGET: usize = 28 * 1024;
/// The table file is never read beyond this (the caps keep it far below: a full table of 100,000 rows is about 20 MiB).
pub const FILE_MAX: u64 = 48 << 20;
/// How often the maintenance thread writes a changed table, and sweeps.
pub const FLUSH_SECS: u64 = 5;
pub const SWEEP_SECS: u64 = 3600;
/// One stored number at most (a corrupt file cannot make the sort overflow).
pub const VALUE_MAX: u64 = 1_000_000_000;

pub const FILE_NAME: &str = "stats.json";
pub const FORMAT: &str = "blt2-stats 1";

/// Column indexes of a row's `v` ([`STATS_COLS`]).
pub const C_GAMES: usize = 0;
pub const C_WINS: usize = 1;
pub const C_KILLS: usize = 3;
pub const C_DEATHS: usize = 4;
pub const C_STREAK: usize = 9;

/// The stored device id of a statistics key: 32 hex of SHA-256("blt2-stats-dev/1" 0x00 key). One-way: the table never holds the key,
/// so a copy of the file cannot be used to speak for a device.
pub fn dev_id(key: &str) -> String {
    use sha2::{Digest, Sha256};
    let mut h = Sha256::new();
    h.update(b"blt2-stats-dev/1\0");
    h.update(key.as_bytes());
    crate::util::hex(&h.finalize()[..16])
}

fn id_ok(s: &str) -> bool {
    s.len() == 32 && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

/// A name or device label as stored: the event calendar's cleaning rule (no control, bidi or zero-width character, spaces trimmed),
/// at most `max` characters, and no leading `[`.
pub fn clean(s: &str, max: usize) -> String {
    let t = crate::event_store::clean_text(s, max + 8);
    let t = t.trim_start_matches('[');
    crate::event_store::clean_text(t, max)
}

/// One stored row.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Row {
    pub dev: String,
    pub name: String,
    #[serde(default, skip_serializing_if = "std::ops::Not::not")]
    pub guest: bool,
    #[serde(default)]
    pub label: String,
    /// [`STATS_COLS`] numbers
    pub v: Vec<u64>,
    /// unix seconds of the first and the last counted game
    pub first: u64,
    pub last: u64,
}

/// One player of a counted game (`crate::lobby_stats` builds them).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct GameEntry {
    pub dev: String,
    pub label: String,
    pub name: String,
    pub guest: bool,
    pub win: bool,
    /// [`STATS_SEAT_COLS`] numbers of the player's seat
    pub seat: Vec<u32>,
}

#[derive(Serialize, Deserialize)]
struct Image {
    format: String,
    #[serde(default)]
    games: u64,
    rows: Vec<Row>,
    #[serde(default)]
    hidden: Vec<String>,
}

#[derive(Debug, Clone)]
pub struct StatsConfig {
    pub dir: PathBuf,
    pub max_rows: usize,
    pub keep_days: u64,
    /// fsync the file and the folder (off only in tests)
    pub fsync: bool,
    pub list_burst: f64,
    pub list_per_s: f64,
    pub mine_burst: f64,
    pub mine_per_s: f64,
}

impl StatsConfig {
    pub fn new(dir: PathBuf) -> Self {
        StatsConfig {
            dir,
            max_rows: ROWS_MAX_DEFAULT,
            keep_days: KEEP_DAYS_DEFAULT,
            fsync: true,
            list_burst: LIST_BURST,
            list_per_s: LIST_PER_S,
            mine_burst: MINE_BURST,
            mine_per_s: MINE_PER_S,
        }
    }
}

/// Why a request was refused.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StatsErr {
    Bad,
    Limit,
    Busy,
}

/// What the store did since start (tests, the boot line).
#[derive(Default)]
pub struct StatsCounters {
    pub games: AtomicU64,
    pub rows_added: AtomicU64,
    pub rows_evicted: AtomicU64,
    pub rows_refused: AtomicU64,
    pub rows_swept: AtomicU64,
    pub resets: AtomicU64,
    pub bad_rows: AtomicU64,
    pub bad_file: AtomicU64,
    pub write_errors: AtomicU64,
    pub writes: AtomicU64,
}

fn inc(c: &AtomicU64) {
    c.fetch_add(1, Ordering::Relaxed);
}

struct State {
    rows: Vec<Row>,
    /// (dev, name, guest) -> index in `rows`
    index: HashMap<(String, String, bool), usize>,
    hidden: BTreeSet<String>,
    games: u64,
    dirty: bool,
    list_rate: crate::util::RateTable,
    mine_rate: crate::util::RateTable,
    global: (f64, u64),
}

impl State {
    fn reindex(&mut self) {
        self.index.clear();
        for (i, r) in self.rows.iter().enumerate() {
            self.index.insert((r.dev.clone(), r.name.clone(), r.guest), i);
        }
    }
    fn dev_rows(&self, dev: &str) -> usize {
        self.rows.iter().filter(|r| r.dev == dev).count()
    }
}

pub struct StatsStore {
    pub cfg: StatsConfig,
    st: Mutex<State>,
    tmp_seq: AtomicU64,
    clock: crate::util::Clock,
    pub counters: StatsCounters,
}

impl std::fmt::Debug for StatsStore {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let (rows, hidden, games) = self.sizes();
        write!(f, "stats_store::StatsStore {{ rows: {}, hidden: {}, games: {} }}", rows, hidden, games)
    }
}

pub fn unix_now_s() -> u64 {
    crate::util::unix_ms() / 1000
}

fn mkdir_private(p: &Path) -> io::Result<()> {
    let mut b = fs::DirBuilder::new();
    b.recursive(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        b.mode(0o700);
    }
    b.create(p)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(p, fs::Permissions::from_mode(0o700))?;
    }
    Ok(())
}

/// A stored row checked: id, name, label and every number in range. None = dropped.
fn checked(mut r: Row) -> Option<Row> {
    if !id_ok(&r.dev) || r.v.len() != STATS_COLS.len() || r.v.iter().any(|x| *x > VALUE_MAX) {
        return None;
    }
    let name = clean(&r.name, NAME_MAX);
    if name.is_empty() || name != r.name {
        return None;
    }
    r.label = clean(&r.label, LABEL_MAX);
    if r.v[C_GAMES] == 0 || r.v[C_WINS] > r.v[C_GAMES] {
        return None;
    }
    Some(r)
}

/// The sort key of a column name: an index of [`STATS_SORTS`]; None = the default order.
pub fn sort_index(sort: &str) -> Option<usize> {
    STATS_SORTS.iter().position(|s| *s == sort)
}

/// The value a row sorts by for `STATS_SORTS[k]`: a stored column, or the win rate (ppm) / kills per death (x1000; no death = kills).
fn sort_value(r: &Row, k: usize) -> u64 {
    let name = STATS_SORTS[k];
    match name {
        "rate" => r.v[C_WINS].saturating_mul(1_000_000) / r.v[C_GAMES].max(1),
        "kd" => r.v[C_KILLS].saturating_mul(1000) / r.v[C_DEATHS].max(1),
        _ => STATS_COLS.iter().position(|c| *c == name).map_or(0, |i| r.v[i]),
    }
}

/// The default order (ruling 329): wins, then the win rate, then kills (all high first); then more games, then the name and the
/// device id, so every server orders the same table the same way.
fn default_cmp(a: &Row, b: &Row) -> std::cmp::Ordering {
    let rate = sort_index("rate").unwrap_or(0);
    b.v[C_WINS]
        .cmp(&a.v[C_WINS])
        .then_with(|| sort_value(b, rate).cmp(&sort_value(a, rate)))
        .then_with(|| b.v[C_KILLS].cmp(&a.v[C_KILLS]))
        .then_with(|| b.v[C_GAMES].cmp(&a.v[C_GAMES]))
        .then_with(|| a.name.cmp(&b.name))
        .then_with(|| a.guest.cmp(&b.guest))
        .then_with(|| a.dev.cmp(&b.dev))
}

/// The order of a StatsList: the column high first, ties in the default order.
pub fn order(rows: &mut [&Row], sort: Option<usize>) {
    match sort {
        Some(k) => rows.sort_by(|a, b| sort_value(b, k).cmp(&sort_value(a, k)).then_with(|| default_cmp(a, b))),
        None => rows.sort_by(|a, b| default_cmp(a, b)),
    }
}

fn wire(r: &Row, rank: usize, me: bool) -> StatsRowWire {
    StatsRowWire { r: rank as u32, n: r.name.clone(), d: r.label.clone(), g: r.guest, m: me, s: r.v.clone() }
}

/// A StatsList answer's parts.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Table {
    pub sort: String,
    pub total: u32,
    pub rows: Vec<StatsRowWire>,
    pub mine: Vec<StatsRowWire>,
}

impl StatsStore {
    /// Open (or create) the store in `cfg.dir` and load its table.
    pub fn open(cfg: StatsConfig) -> io::Result<Arc<StatsStore>> {
        mkdir_private(&cfg.dir)?;
        let s = Arc::new(StatsStore {
            st: Mutex::new(State {
                rows: Vec::new(),
                index: HashMap::new(),
                hidden: BTreeSet::new(),
                games: 0,
                dirty: false,
                list_rate: crate::util::RateTable::new(crate::lobby::ABUSE_TABLE_SLOTS, cfg.list_burst, cfg.list_per_s),
                mine_rate: crate::util::RateTable::new(crate::lobby::ABUSE_TABLE_SLOTS, cfg.mine_burst, cfg.mine_per_s),
                global: (GLOBAL_LIST_BURST, 0),
            }),
            cfg,
            tmp_seq: AtomicU64::new(0),
            clock: crate::util::Clock::new(),
            counters: StatsCounters::default(),
        });
        if let Ok(rd) = fs::read_dir(&s.cfg.dir) {
            for e in rd.flatten() {
                let n = e.file_name().to_string_lossy().into_owned();
                if n.starts_with(&format!(".{}.", FILE_NAME)) && n.ends_with(".tmp") {
                    let _ = fs::remove_file(e.path());
                }
            }
        }
        let now = unix_now_s();
        s.load(now);
        s.sweep(now);
        s.flush();
        Ok(s)
    }

    fn load(&self, now: u64) {
        let path = self.cfg.dir.join(FILE_NAME);
        let mut buf = Vec::new();
        match fs::File::open(&path) {
            Err(_) => return,
            Ok(f) => {
                if f.take(FILE_MAX + 1).read_to_end(&mut buf).is_err() {
                    buf.clear();
                    buf.extend_from_slice(b"\xff");
                }
            }
        }
        let img = if buf.len() as u64 > FILE_MAX { None } else { serde_json::from_slice::<Image>(&buf).ok() };
        let Some(img) = img.filter(|i| i.format == FORMAT) else {
            inc(&self.counters.bad_file);
            let aside = self.cfg.dir.join(format!("{}.bad-{}", FILE_NAME, now));
            let _ = fs::rename(&path, &aside);
            eprintln!("[stats] {} is not a leaderboard file: moved to {} and started empty", FILE_NAME, aside.display());
            return;
        };
        let mut st = self.st.lock().unwrap();
        let mut rows: Vec<Row> = Vec::new();
        let mut seen: HashMap<(String, String, bool), ()> = HashMap::new();
        let mut per_dev: HashMap<String, usize> = HashMap::new();
        for r in img.rows {
            match checked(r) {
                Some(r) => {
                    let k = (r.dev.clone(), r.name.clone(), r.guest);
                    let pd = per_dev.entry(r.dev.clone()).or_insert(0);
                    if seen.contains_key(&k) || *pd >= ROWS_PER_DEV_MAX || rows.len() >= self.cfg.max_rows {
                        inc(&self.counters.bad_rows);
                        st.dirty = true;
                        continue;
                    }
                    *pd += 1;
                    seen.insert(k, ());
                    rows.push(r);
                }
                None => {
                    inc(&self.counters.bad_rows);
                    st.dirty = true;
                }
            }
        }
        st.rows = rows;
        st.reindex();
        let devs: BTreeSet<String> = st.rows.iter().map(|r| r.dev.clone()).collect();
        st.hidden = img.hidden.into_iter().filter(|h| id_ok(h) && devs.contains(h)).collect();
        st.games = img.games;
    }

    fn write_atomic(&self, name: &str, bytes: &[u8]) -> io::Result<()> {
        let seq = self.tmp_seq.fetch_add(1, Ordering::Relaxed);
        let tmp = self.cfg.dir.join(format!(".{}.{}.{}.tmp", name, std::process::id(), seq));
        let res = (|| {
            let mut o = fs::OpenOptions::new();
            o.write(true).create_new(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                o.mode(0o600);
            }
            let mut f = o.open(&tmp)?;
            f.write_all(bytes)?;
            if self.cfg.fsync {
                f.sync_all()?;
            }
            drop(f);
            fs::rename(&tmp, self.cfg.dir.join(name))?;
            #[cfg(unix)]
            if self.cfg.fsync {
                fs::File::open(&self.cfg.dir)?.sync_all()?;
            }
            Ok(())
        })();
        if res.is_err() {
            let _ = fs::remove_file(&tmp);
        }
        res
    }

    /// Write the table when it changed since the last write. Returns whether a write happened.
    pub fn flush(&self) -> bool {
        let bytes = {
            let mut st = self.st.lock().unwrap();
            if !st.dirty {
                return false;
            }
            let img = Image { format: FORMAT.into(), games: st.games, rows: st.rows.clone(), hidden: st.hidden.iter().cloned().collect() };
            match serde_json::to_vec(&img) {
                Ok(b) => {
                    st.dirty = false;
                    b
                }
                Err(_) => return false,
            }
        };
        match self.write_atomic(FILE_NAME, &bytes) {
            Ok(()) => {
                inc(&self.counters.writes);
                true
            }
            Err(e) => {
                inc(&self.counters.write_errors);
                eprintln!("[stats] write error: {}", e);
                self.st.lock().unwrap().dirty = true; // try again at the next flush
                false
            }
        }
    }

    /// Rows not played for `keep_days` go; a hidden mark without rows goes with them. Returns the rows removed.
    pub fn sweep(&self, now: u64) -> usize {
        let cut = now.saturating_sub(self.cfg.keep_days.saturating_mul(86_400));
        let mut st = self.st.lock().unwrap();
        let before = st.rows.len();
        st.rows.retain(|r| r.last >= cut);
        let n = before - st.rows.len();
        if n > 0 {
            st.reindex();
            let devs: BTreeSet<String> = st.rows.iter().map(|r| r.dev.clone()).collect();
            st.hidden.retain(|h| devs.contains(h));
            st.dirty = true;
            self.counters.rows_swept.fetch_add(n as u64, Ordering::Relaxed);
        }
        n
    }

    /// Count one game (the lobby decided it: a majority of the stations agreed). Every entry's device is shown again (its toggle is
    /// on, or it would not be an entry). Returns the rows updated.
    pub fn count_game(&self, entries: &[GameEntry], now: u64) -> usize {
        let mut st = self.st.lock().unwrap();
        let mut n = 0;
        for e in entries {
            if !id_ok(&e.dev) || e.seat.len() != STATS_SEAT_COLS.len() {
                continue;
            }
            let name = clean(&e.name, NAME_MAX);
            if name.is_empty() {
                continue;
            }
            let label = clean(&e.label, LABEL_MAX);
            let key = (e.dev.clone(), name.clone(), e.guest);
            let i = match st.index.get(&key) {
                Some(i) => *i,
                None => {
                    if st.dev_rows(&e.dev) >= ROWS_PER_DEV_MAX {
                        inc(&self.counters.rows_refused);
                        continue;
                    }
                    if st.rows.len() >= self.cfg.max_rows {
                        // the least recently played row makes room
                        if let Some((j, _)) = st.rows.iter().enumerate().min_by_key(|(j, r)| (r.last, *j)) {
                            st.rows.swap_remove(j);
                            inc(&self.counters.rows_evicted);
                        }
                    }
                    st.rows.push(Row { dev: e.dev.clone(), name, guest: e.guest, label: String::new(), v: vec![0; STATS_COLS.len()], first: now, last: now });
                    st.reindex();
                    inc(&self.counters.rows_added);
                    st.rows.len() - 1
                }
            };
            let r = &mut st.rows[i];
            r.label = label;
            r.last = now;
            r.v[C_GAMES] = (r.v[C_GAMES] + 1).min(VALUE_MAX);
            if e.win {
                r.v[C_WINS] = (r.v[C_WINS] + 1).min(VALUE_MAX);
            }
            for (k, x) in e.seat.iter().enumerate() {
                let c = k + 2; // STATS_COLS = games, wins, then the seat columns
                if c == C_STREAK {
                    r.v[c] = r.v[c].max(u64::from(*x));
                } else {
                    r.v[c] = (r.v[c] + u64::from(*x)).min(VALUE_MAX);
                }
            }
            st.hidden.remove(&e.dev);
            n += 1;
        }
        st.games += 1;
        st.dirty = true;
        inc(&self.counters.games);
        n
    }

    /// A device's toggle as its app said it (a join, a StatsMine): off hides the device's rows, on shows them again. Nothing is
    /// stored for a device without rows. Returns whether something changed.
    pub fn note_device(&self, dev: &str, on: bool) -> bool {
        if !id_ok(dev) {
            return false;
        }
        let mut st = self.st.lock().unwrap();
        let changed = if on {
            st.hidden.remove(dev)
        } else if st.rows.iter().any(|r| r.dev == dev) {
            st.hidden.insert(dev.to_string())
        } else {
            false
        };
        if changed {
            st.dirty = true;
        }
        changed
    }

    /// StatsMine: the device's key, its toggle, and the reset. `src` = the rate-limit source (None: exempt). Returns (on, removed).
    pub fn mine(&self, key: &str, on: bool, reset: bool, src: Option<IpAddr>) -> Result<(bool, u32), StatsErr> {
        if !crate::proto::lobby::stats_key_valid(key) {
            return Err(StatsErr::Bad);
        }
        if let Some(ip) = src {
            let now = self.clock.now_us();
            if !self.st.lock().unwrap().mine_rate.allow(now, ip) {
                return Err(StatsErr::Limit);
            }
        }
        let dev = dev_id(key);
        let mut removed = 0u32;
        if reset {
            let mut st = self.st.lock().unwrap();
            let before = st.rows.len();
            st.rows.retain(|r| r.dev != dev);
            removed = (before - st.rows.len()) as u32;
            st.hidden.remove(&dev);
            if removed > 0 {
                st.reindex();
                st.dirty = true;
            }
            inc(&self.counters.resets);
        }
        self.note_device(&dev, on);
        Ok((on, removed))
    }

    /// StatsList: the top [`TOP_ROWS`] rows by `sort` (hidden devices left out) and, with `key`, the device's own rows (their ranks
    /// in the same order; a hidden device sees its own rows too, so the page can show what is kept). `src` as in [`Self::mine`].
    pub fn list(&self, sort: &str, key: Option<&str>, src: Option<IpAddr>) -> Result<Table, StatsErr> {
        if key.is_some_and(|k| !crate::proto::lobby::stats_key_valid(k)) || sort.len() > 16 {
            return Err(StatsErr::Bad);
        }
        let now = self.clock.now_us();
        let mut st = self.st.lock().unwrap();
        if let Some(ip) = src {
            if !st.list_rate.allow(now, ip) {
                return Err(StatsErr::Limit);
            }
        }
        if !crate::util::bucket_take(&mut st.global, now, GLOBAL_LIST_BURST, GLOBAL_LIST_PER_S) {
            return Err(StatsErr::Busy);
        }
        let k = sort_index(sort);
        let me = key.map(dev_id);
        let mut v: Vec<&Row> = st.rows.iter().filter(|r| !st.hidden.contains(&r.dev) || me.as_deref() == Some(r.dev.as_str())).collect();
        order(&mut v, k);
        let mut top = Vec::new();
        let mut mine = Vec::new();
        let mut rank = 0usize;
        let mut total = 0u32;
        for r in v {
            let own = me.as_deref() == Some(r.dev.as_str());
            if st.hidden.contains(&r.dev) {
                // the device's own hidden rows: listed as its own, never ranked among the others
                mine.push(wire(r, 0, true));
                continue;
            }
            rank += 1;
            total += 1;
            if top.len() < TOP_ROWS {
                top.push(wire(r, rank, own));
            }
            if own && mine.len() < ROWS_PER_DEV_MAX {
                mine.push(wire(r, rank, true));
            }
        }
        let size = |w: &StatsRowWire| serde_json::to_string(w).map_or(usize::MAX / 4, |j| j.len() + 1);
        let mut left = ANSWER_BUDGET.saturating_sub(mine.iter().map(size).sum());
        let mut rows = Vec::new();
        for w in top {
            let n = size(&w);
            if n > left {
                break;
            }
            left -= n;
            rows.push(w);
        }
        Ok(Table { sort: k.map_or_else(String::new, |i| STATS_SORTS[i].to_string()), total, rows, mine })
    }

    /// Rows held, hidden devices, games counted (boot line, tests).
    pub fn sizes(&self) -> (usize, usize, u64) {
        let st = self.st.lock().unwrap();
        (st.rows.len(), st.hidden.len(), st.games)
    }

    /// A copy of the rows (tests).
    pub fn rows(&self) -> Vec<Row> {
        self.st.lock().unwrap().rows.clone()
    }

    pub fn counters_line(&self) -> String {
        let c = &self.counters;
        let g = |a: &AtomicU64| a.load(Ordering::Relaxed);
        format!(
            "games={} added={} evicted={} refused={} swept={} resets={} bad_rows={} bad_file={} writes={} write_errors={}",
            g(&c.games),
            g(&c.rows_added),
            g(&c.rows_evicted),
            g(&c.rows_refused),
            g(&c.rows_swept),
            g(&c.resets),
            g(&c.bad_rows),
            g(&c.bad_file),
            g(&c.writes),
            g(&c.write_errors)
        )
    }
}

/// The `blt2-stats` maintenance thread: writes a changed table every [`FLUSH_SECS`] s, sweeps every hour. `log`: one line per sweep
/// (counts only: no names, no ids, no addresses).
pub fn spawn_maintenance(store: Arc<StatsStore>, log: bool) {
    let _ = std::thread::Builder::new().name("blt2-stats".into()).spawn(move || {
        let mut last_sweep = std::time::Instant::now();
        loop {
            std::thread::sleep(Duration::from_secs(FLUSH_SECS));
            store.flush();
            if last_sweep.elapsed() >= Duration::from_secs(SWEEP_SECS) {
                last_sweep = std::time::Instant::now();
                let n = store.sweep(unix_now_s());
                if n > 0 && log {
                    eprintln!("[stats] swept {} ({})", n, store.counters_line());
                }
            }
        }
    });
}

// ------------------------------------------------------------------ blt2-server flags

/// `--stats on|off` (default off), `--stats-dir PATH` (required with on), `--stats-max-rows N` (20000, 1..=100000), `--stats-days N`
/// (365, 1..=3650). On needs `--mode dedicated` (LAN games are not counted, ruling 330 defaults). Exits with a usage line on a bad
/// combination.
pub fn flags(args: &crate::util::Args, dedicated: bool) -> Option<StatsConfig> {
    let on = match args.get("--stats").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--stats on|off, not {v}");
            std::process::exit(2);
        }
    };
    let dir = args.get("--stats-dir");
    let max: usize = args.parse("--stats-max-rows", ROWS_MAX_DEFAULT);
    let days: u64 = args.parse("--stats-days", KEEP_DAYS_DEFAULT);
    if !on {
        return None;
    }
    if !dedicated {
        eprintln!("--stats on needs --mode dedicated (W-LIDER: the leaderboard counts internet-server games only)");
        std::process::exit(2);
    }
    let Some(dir) = dir.filter(|d| !d.is_empty()) else {
        eprintln!("--stats on needs --stats-dir PATH");
        std::process::exit(2);
    };
    if max == 0 || max > ROWS_MAX_BOUND {
        eprintln!("--stats-max-rows must be 1..={}", ROWS_MAX_BOUND);
        std::process::exit(2);
    }
    if days == 0 || days > KEEP_DAYS_BOUND {
        eprintln!("--stats-days must be 1..={}", KEEP_DAYS_BOUND);
        std::process::exit(2);
    }
    let mut c = StatsConfig::new(PathBuf::from(dir));
    c.max_rows = max;
    c.keep_days = days;
    Some(c)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmpdir(tag: &str) -> PathBuf {
        let mut b = [0u8; 8];
        crate::util::os_random(&mut b);
        let d = std::env::temp_dir().join(format!("blt2-stats-{}-{}", tag, crate::util::hex(&b)));
        let _ = fs::remove_dir_all(&d);
        d
    }
    fn cfg(d: &Path) -> StatsConfig {
        let mut c = StatsConfig::new(d.to_path_buf());
        c.fsync = false;
        c
    }
    fn key(i: u8) -> String {
        format!("{:032x}", 0xabc0_0000_u64 + u64::from(i))
    }
    fn entry(k: &str, name: &str, win: bool, kills: u32) -> GameEntry {
        let mut seat = vec![0u32; STATS_SEAT_COLS.len()];
        seat[0] = u32::from(win) * 3; // rounds won
        seat[1] = kills;
        seat[2] = 1;
        seat[7] = kills; // streak
        GameEntry { dev: dev_id(k), label: "macOS".into(), name: name.into(), guest: false, win, seat }
    }

    #[test]
    fn dev_id_is_one_way_and_stable() {
        let a = dev_id(&key(1));
        assert_eq!(a.len(), 32);
        assert_eq!(a, dev_id(&key(1)));
        assert_ne!(a, dev_id(&key(2)));
        assert!(!a.contains(&key(1)));
    }

    #[test]
    fn counting_ordering_restart_and_reset() {
        let d = tmpdir("count");
        let s = StatsStore::open(cfg(&d)).unwrap();
        let now = unix_now_s(); // rows older than keep_days would be swept at the restart below
        s.count_game(&[entry(&key(1), "Ayla", true, 4), entry(&key(2), "Berk", false, 6)], now);
        s.count_game(&[entry(&key(1), "Ayla", false, 1), entry(&key(2), "Berk", true, 2)], now + 1);
        s.count_game(&[entry(&key(1), "Ayla", true, 0), entry(&key(3), "Cem", true, 9)], now + 2);
        let t = s.list("", None, None).unwrap();
        assert_eq!(t.total, 3);
        // wins: Ayla 2, Berk 1, Cem 1; Berk and Cem tie on wins: rate Cem 100% > Berk 50%
        let names: Vec<&str> = t.rows.iter().map(|r| r.n.as_str()).collect();
        assert_eq!(names, ["Ayla", "Cem", "Berk"]);
        assert_eq!(t.rows[0].s[C_GAMES], 3);
        assert_eq!(t.rows[0].s[C_WINS], 2);
        assert_eq!(t.rows[0].s[C_KILLS], 5);
        assert_eq!(t.rows[0].s[C_STREAK], 4, "the longest streak, not a sum");
        assert_eq!(t.rows[0].s[2], 6, "rounds won summed");
        // sort by kills: Cem 9, Berk 8, Ayla 5
        let t = s.list("kills", None, None).unwrap();
        assert_eq!(t.sort, "kills");
        assert_eq!(t.rows.iter().map(|r| r.n.as_str()).collect::<Vec<_>>(), ["Cem", "Berk", "Ayla"]);
        // an unknown sort is the default order
        assert_eq!(s.list("bogus", None, None).unwrap().sort, "");
        // own rows marked
        let t = s.list("", Some(&key(2)), None).unwrap();
        assert_eq!(t.mine.len(), 1);
        assert_eq!(t.mine[0].n, "Berk");
        assert_eq!(t.mine[0].r, 3);
        assert!(t.rows[2].m && !t.rows[0].m);
        // restart: the same table
        assert!(s.flush());
        drop(s);
        let s = StatsStore::open(cfg(&d)).unwrap();
        assert_eq!(s.list("", None, None).unwrap().rows, t.rows.iter().map(|r| StatsRowWire { m: false, ..r.clone() }).collect::<Vec<_>>());
        // reset of device 1
        assert_eq!(s.mine(&key(1), true, true, None).unwrap(), (true, 1));
        assert_eq!(s.list("", None, None).unwrap().total, 2);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn same_name_two_devices_two_rows_and_guests_apart() {
        let d = tmpdir("devs");
        let s = StatsStore::open(cfg(&d)).unwrap();
        let mut g = entry(&key(1), "Ayla", false, 1);
        g.guest = true;
        s.count_game(&[entry(&key(1), "Ayla", true, 1), entry(&key(2), "Ayla", false, 1), g], 10);
        assert_eq!(s.list("", None, None).unwrap().total, 3);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn toggle_hides_and_shows() {
        let d = tmpdir("hide");
        let s = StatsStore::open(cfg(&d)).unwrap();
        s.count_game(&[entry(&key(1), "Ayla", true, 1), entry(&key(2), "Berk", false, 1)], 10);
        assert!(s.note_device(&dev_id(&key(1)), false));
        let t = s.list("", Some(&key(1)), None).unwrap();
        assert_eq!(t.total, 1);
        assert_eq!(t.rows[0].n, "Berk");
        assert_eq!(t.mine.len(), 1, "the hidden device still sees its own rows");
        assert_eq!(t.mine[0].r, 0);
        // a device without rows leaves nothing behind
        assert!(!s.note_device(&dev_id(&key(9)), false));
        assert_eq!(s.sizes().1, 1);
        assert!(s.note_device(&dev_id(&key(1)), true));
        assert_eq!(s.list("", None, None).unwrap().total, 2);
        // counting a game of a hidden device's player shows it again (its toggle is on, or it would not be counted)
        s.note_device(&dev_id(&key(1)), false);
        s.count_game(&[entry(&key(1), "Ayla", true, 1)], 20);
        assert_eq!(s.list("", None, None).unwrap().total, 2);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn limits_rows_per_device_total_rows_sweep_and_rate() {
        let d = tmpdir("limits");
        let mut c = cfg(&d);
        c.max_rows = 20;
        c.keep_days = 1;
        let s = StatsStore::open(c).unwrap();
        for i in 0..(ROWS_PER_DEV_MAX + 3) {
            s.count_game(&[entry(&key(1), &format!("N{i}"), false, 0)], 100);
        }
        assert_eq!(s.sizes().0, ROWS_PER_DEV_MAX, "a device holds at most ROWS_PER_DEV_MAX rows");
        for i in 0..10u8 {
            s.count_game(&[entry(&key(10 + i), "Ayla", false, 0)], 200 + u64::from(i));
        }
        assert_eq!(s.sizes().0, 20, "the table holds at most max_rows (oldest played go first)");
        assert_eq!(s.sweep(86_400 + 205), 20 - 5, "rows not played for keep_days are swept");
        // the list's per-source budget
        let ip: IpAddr = "203.0.113.9".parse().unwrap();
        let mut refused = 0;
        for _ in 0..40 {
            if s.list("", None, Some(ip)) == Err(StatsErr::Limit) {
                refused += 1;
            }
        }
        assert!(refused >= 15, "per-source list budget: {refused}");
        assert_eq!(s.list("x".repeat(17).as_str(), None, None), Err(StatsErr::Bad));
        assert_eq!(s.list("", Some("ABC"), None), Err(StatsErr::Bad));
        assert_eq!(s.mine("zz", true, false, None), Err(StatsErr::Bad));
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn worst_case_answer_fits_the_lobby_cap() {
        let d = tmpdir("budget");
        let s = StatsStore::open(cfg(&d)).unwrap();
        let now = unix_now_s();
        let long = "Ğ".repeat(NAME_MAX);
        for i in 0..200u32 {
            let mut e = entry(&format!("{:032x}", 0x1000 + i), &format!("{}{}", &long[..long.len() - 8], i % 10), true, 0);
            e.label = "Ş".repeat(LABEL_MAX);
            e.name = format!("{}{:02}", "Ğ".repeat(NAME_MAX - 2), i % 100);
            e.seat = vec![u32::MAX / 2; STATS_SEAT_COLS.len()];
            s.count_game(&[e], now);
        }
        // every number at its bound
        {
            let mut st = s.st.lock().unwrap();
            for r in st.rows.iter_mut() {
                for v in r.v.iter_mut() {
                    *v = VALUE_MAX;
                }
            }
        }
        let t = s.list("", Some(&format!("{:032x}", 0x1000 + 7)), None).unwrap();
        let x = crate::proto::lobby::ServerResponseExt::StatsTable {
            cols: STATS_COLS.iter().map(|c| c.to_string()).collect(),
            sort: t.sort.clone(),
            total: t.total,
            rows: t.rows.clone(),
            mine: t.mine.clone(),
        };
        let j = serde_json::to_string(&x).unwrap();
        assert!(j.len() < 32 * 1024, "{} bytes", j.len());
        assert!(t.rows.len() >= 50, "rows {}", t.rows.len());
        assert_eq!(t.mine.len(), 1);
        let _ = fs::remove_dir_all(&d);
    }

    #[test]
    fn torn_or_foreign_file_starts_empty_and_bad_rows_drop() {
        let d = tmpdir("torn");
        mkdir_private(&d).unwrap();
        fs::write(d.join(FILE_NAME), b"{\"format\":\"blt2-stats 1\",\"rows\":[").unwrap();
        let s = StatsStore::open(cfg(&d)).unwrap();
        assert_eq!(s.sizes().0, 0);
        assert!(fs::read_dir(&d).unwrap().flatten().any(|e| e.file_name().to_string_lossy().contains(".bad-")));
        drop(s);
        let good = Row { dev: dev_id(&key(1)), name: "Ayla".into(), guest: false, label: "macOS".into(), v: { let mut v = vec![0; 16]; v[0] = 2; v[1] = 1; v }, first: unix_now_s(), last: unix_now_s() };
        let bad_wins = Row { v: { let mut v = vec![0; 16]; v[0] = 1; v[1] = 2; v }, name: "Berk".into(), ..good.clone() };
        let bad_name = Row { name: "\u{202e}x".into(), ..good.clone() };
        let img = Image { format: FORMAT.into(), games: 3, rows: vec![good.clone(), bad_wins, bad_name], hidden: vec!["nothex".into()] };
        fs::write(d.join(FILE_NAME), serde_json::to_vec(&img).unwrap()).unwrap();
        let s = StatsStore::open(cfg(&d)).unwrap();
        assert_eq!(s.rows(), vec![good]);
        assert_eq!(s.sizes(), (1, 0, 3));
        let _ = fs::remove_dir_all(&d);
    }
}
