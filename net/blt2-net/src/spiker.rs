//! 3.7 Z-SUNUCU (row O-054, rulings 453-458; docs/v37/SPIKER_PROTOCOL.md, docs/v37/Z-SUNUCU.md): the game server's half of the
//! commentator: the lines of a stored match beside its replay (`<match_id>.b5y`), and the hand-over of a match to the separate
//! program that has them written (`net/spiker/blt2_spiker.py`, its own user, its own unit; only that program has the key).
//!
//! - **Nothing waits.** A request reads the index and one small file and is answered at once; a match to be written goes into
//!   [`Inner::jobs`] and the `blt2-spiker` thread ([`spawn`]) talks to the program over loopback TCP with short timeouts. That
//!   thread shares no lock with the relay, and none of its locks is held while it talks. Program dead, slow or missing:
//!   the requests answer SPIKER_OFF or `writing`, nothing else changes.
//! - **Why loopback TCP:** the live unit allows AF_INET / AF_INET6 only (no Unix socket), sees no other folder than its own and
//!   its folders are closed to every other user; both programs keep their sandboxes as they are. Every line both ways
//!   carries an HMAC-SHA256 under a secret file ([`read_token`]), so another program on that port can neither ask for a
//!   match nor put a text on a screen.
//! - **Once per match.** The lines are written once and never replaced; the program keeps its own ledger by the job's key, so a
//!   restart of the game server in the middle asks again and gets the same result, without a second paid request.
//! - **Names** come from the header of the server's own file; the client sends numbers only ([`crate::proto::spiker::Moment`]).
//! - **The answer is checked again here** ([`good_lines`]): what the program sends is not trusted either.

use std::collections::{BTreeMap, HashMap};
use std::io::{Read, Write};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::path::Path;
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use hmac::{Hmac, KeyInit, Mac};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};

use crate::proto::spiker::{good_lines, keys, list_valid, style_ok, Line, Moment, LIST_V, MOMENTS_MAX};
use crate::replay_store::Store;
use crate::util::{bucket_take, hex};

/// `SpikerState.wait_ms` while a match is being written.
pub const WAIT_MS: u32 = 2000;
/// New matches per source (IPv4 address or IPv6 /64) per hour, and server-wide per hour (as the replay uploads). The money caps are
/// the program's own.
pub const SRC_BURST: f64 = 10.0;
pub const GLOBAL_BURST: f64 = 60.0;
/// Entries of the per-source table (a full table refuses a new source after forgetting the refilled ones).
pub const TABLE_MAX: usize = 4096;
/// Matches being written at once.
pub const JOBS_MAX: usize = 8;
/// A match is given up after this long without a result (the program keeps its own result: a later request gets it).
pub const JOB_MAX: Duration = Duration::from_secs(15 * 60);
/// How often the thread asks the program: its state, and the jobs' results.
pub const STATE_EVERY: Duration = Duration::from_secs(20);
pub const JOB_EVERY: Duration = Duration::from_secs(1);
/// One exchange with the program.
pub const CONNECT_TIMEOUT: Duration = Duration::from_millis(1000);
pub const IO_TIMEOUT: Duration = Duration::from_millis(3000);
/// The program's answer line at most (64 worst-case lines are < 27 KiB), and a stored line file.
pub const ANSWER_MAX: usize = 64 * 1024;
pub const FILE_MAX: u64 = 64 * 1024;
/// How long a refusal of the program for one match is remembered.
const FAILED_KEEP: Duration = Duration::from_secs(24 * 3600);
const LIMIT_KEEP: Duration = Duration::from_secs(300);
const OUTCOMES_MAX: usize = 1024;
/// First word of a line file.
pub const FORMAT: &str = "blt2-spiker 1";
const REQ_LABEL: &[u8] = b"blt2-spiker req 1\n";
const ANS_LABEL: &[u8] = b"blt2-spiker ans 1\n";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Refused {
    Off,
    Bad,
    NotFound,
    Limit,
    Busy,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Got {
    Lines(LineFile),
    None,
    Writing,
    Failed,
}

/// `<match_id>.b5y`: one JSON object and LF.
#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct LineFile {
    pub format: String,
    pub id: String,
    pub v: u32,
    pub style: String,
    pub created_unix: u64,
    pub lines: Vec<Line>,
}

impl LineFile {
    /// Strict: the format, the match, a style's word, 1..=64 lines with different keys and texts that pass the check (`names` =
    /// the record's).
    pub fn parse(b: &[u8], id: &str, names: &[String]) -> Option<LineFile> {
        let f: LineFile = serde_json::from_slice(b).ok()?;
        let ks: Vec<String> = f.lines.iter().map(|l| l.k.clone()).collect();
        let once = ks.iter().enumerate().all(|(i, k)| !ks[..i].contains(k) && k.len() <= 16);
        (f.format == FORMAT
            && f.id == id
            && (1..=LIST_V).contains(&f.v)
            && style_ok(&f.style)
            && (1..=MOMENTS_MAX).contains(&f.lines.len())
            && once
            && good_lines(&ks, &f.lines, names).len() == f.lines.len())
        .then_some(f)
    }
}

#[derive(Clone, Debug)]
pub struct SpikerConfig {
    /// the program's address (loopback only: [`flags`])
    pub addr: SocketAddr,
    pub token: Vec<u8>,
    pub src_burst: f64,
    pub global_burst: f64,
}

/// What the program said last.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Writer {
    /// it takes matches
    On,
    /// today's or this month's cap is reached
    Limit,
    /// switched off, without a key, without credit, or not reachable
    Off,
}

#[derive(Clone)]
struct Job {
    key: String,
    upload: bool,
    names: Vec<String>,
    keys: Vec<String>,
    /// per key the seats its moment names ([`Moment::seats`])
    seats: Vec<u32>,
    v: u32,
    /// the `write` request, ready to send
    line: String,
    since: Instant,
    next: Instant,
}

#[derive(Default)]
struct Inner {
    jobs: BTreeMap<[u8; 32], Job>,
    out: HashMap<[u8; 32], (Outcome, Instant)>,
    src: HashMap<IpAddr, (f64, u64)>,
    global: (f64, u64),
    writer: Option<Writer>,
    /// a match was taken since the thread's last sleep (REV-ZS-10: a `notify` before the thread waits is not heard)
    woken: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Outcome {
    Failed,
    Limit,
}

/// Counters (tests, the startup line).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Counters {
    pub asked: u64,
    pub taken: u64,
    pub stored: u64,
    pub failed: u64,
    pub refused: u64,
    pub expired: u64,
    pub gone: u64,
    pub bad_answers: u64,
}

pub struct Spiker {
    pub cfg: SpikerConfig,
    store: Arc<Store>,
    inner: Mutex<Inner>,
    wake: Condvar,
    counters: Mutex<Counters>,
}

impl std::fmt::Debug for Spiker {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "spiker::Spiker {{ addr: {} }}", self.cfg.addr) // never the token
    }
}

// ------------------------------------------------------------------ the lines between the two programs

#[derive(Serialize)]
struct WireName<'a> {
    seat: u8,
    name: &'a str,
}

#[derive(Serialize)]
struct WireWrite<'a> {
    op: &'a str,
    key: &'a str,
    v: u32,
    names: Vec<WireName<'a>>,
    m: &'a [Moment],
}

/// The program's answer. `r`: "on" | "limit" | "off" (state); "writing" | "done" | "failed" | "limit" | "off" | "busy" (write).
#[derive(Debug, Deserialize)]
struct WireAnswer {
    r: String,
    #[serde(default)]
    style: String,
    #[serde(default)]
    lines: Vec<Line>,
}

fn mac(token: &[u8], parts: &[&[u8]]) -> Hmac<Sha256> {
    let mut m = <Hmac<Sha256> as KeyInit>::new_from_slice(token).expect("hmac key");
    for p in parts {
        m.update(p);
    }
    m
}

/// `<64 hex HMAC> <32 hex nonce> <json>\n`; the answer is `<64 hex HMAC over the nonce and the json> <json>\n`.
pub fn seal_request(token: &[u8], nonce: &str, json: &str) -> String {
    let h = mac(token, &[REQ_LABEL, nonce.as_bytes(), b"\n", json.as_bytes()]);
    format!("{} {} {}\n", hex(&h.finalize().into_bytes()), nonce, json)
}

/// The JSON of an answer line whose HMAC is right.
pub fn open_answer<'a>(token: &[u8], nonce: &str, line: &'a [u8]) -> Option<&'a str> {
    let s = std::str::from_utf8(line).ok()?.strip_suffix('\n')?;
    let (h, json) = s.split_at_checked(64)?;
    let json = json.strip_prefix(' ')?;
    let want = crate::util::unhex(h)?;
    mac(token, &[ANS_LABEL, nonce.as_bytes(), b"\n", json.as_bytes()]).verify_slice(&want).ok()?;
    Some(json)
}

/// One request, one answer, bounded in time and size.
fn exchange(cfg: &SpikerConfig, json: &str) -> Option<WireAnswer> {
    let mut n = [0u8; 16];
    crate::util::os_random(&mut n);
    let nonce = hex(&n);
    let mut s = TcpStream::connect_timeout(&cfg.addr, CONNECT_TIMEOUT).ok()?;
    let end = Instant::now() + IO_TIMEOUT;
    s.set_write_timeout(Some(IO_TIMEOUT)).ok()?;
    s.write_all(seal_request(&cfg.token, &nonce, json).as_bytes()).ok()?;
    let mut buf = Vec::new();
    let mut chunk = [0u8; 4096];
    loop {
        let left = end.saturating_duration_since(Instant::now());
        if left.is_zero() || buf.len() > ANSWER_MAX {
            return None;
        }
        s.set_read_timeout(Some(left)).ok()?;
        match s.read(&mut chunk) {
            Ok(0) => break,
            Ok(k) => {
                buf.extend_from_slice(&chunk[..k]);
                if buf.last() == Some(&b'\n') {
                    break;
                }
            }
            Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
            Err(_) => return None,
        }
    }
    serde_json::from_str(open_answer(&cfg.token, &nonce, &buf)?).ok()
}

/// The program's name for a job: nothing it could look the match up with; the server's own recording that replaced an
/// uploaded file of the same id is another job (the uploaded file's lines went with it).
pub fn job_key(id: &[u8; 32], upload: bool) -> String {
    let mut h = Sha256::new();
    h.update(b"blt2-spiker job 1\n");
    h.update(id);
    h.update([upload as u8]);
    let d: [u8; 32] = h.finalize().into();
    hex(&d[..16])
}

fn id_of(s: &str) -> Option<[u8; 32]> {
    if !crate::replay_store::id_valid(s) {
        return None;
    }
    crate::util::unhex(s)?.try_into().ok()
}

impl Spiker {
    pub fn new(store: Arc<Store>, cfg: SpikerConfig) -> Arc<Spiker> {
        Arc::new(Spiker { cfg, store, inner: Mutex::new(Inner::default()), wake: Condvar::new(), counters: Mutex::new(Counters::default()) })
    }

    fn lock(&self) -> std::sync::MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn count(&self, f: impl FnOnce(&mut Counters)) {
        if let Ok(mut c) = self.counters.lock() {
            f(&mut c);
        }
    }

    pub fn counters(&self) -> Counters {
        self.counters.lock().map(|c| c.clone()).unwrap_or_default()
    }

    /// Whether ReplayList says `spiker`: the program answered (and is not off), or some stored match has its lines. A server
    /// whose program is missing, off or without a key answers byte for byte as one without the feature.
    pub fn offered(&self) -> bool {
        matches!(self.lock().writer, Some(Writer::On | Writer::Limit)) || self.store.spiker_files() > 0
    }

    pub fn writer(&self) -> Option<Writer> {
        self.lock().writer
    }

    pub fn pending(&self) -> usize {
        self.lock().jobs.len()
    }

    /// The lines on the disk; Failed for a file that is not ours (it is never written a second time).
    fn stored(&self, id: &str, bin: &[u8; 32]) -> Option<Got> {
        let b = self.store.read_spiker(bin)?;
        let names: Vec<String> = self.store.header(bin)?.players.into_iter().map(|p| p.name).collect();
        Some(LineFile::parse(&b, id, &names).map_or(Got::Failed, Got::Lines))
    }

    /// SpikerGet.
    pub fn get(&self, id: &str) -> Result<Got, Refused> {
        self.count(|c| c.asked += 1);
        let bin = id_of(id).ok_or(Refused::Bad)?;
        if self.store.header(&bin).is_none() {
            return Err(Refused::NotFound);
        }
        if let Some(g) = self.stored(id, &bin) {
            return Ok(g);
        }
        let g = self.lock();
        if g.jobs.contains_key(&bin) {
            return Ok(Got::Writing);
        }
        Ok(match g.out.get(&bin) {
            Some((Outcome::Failed, until)) if Instant::now() < *until => Got::Failed,
            _ => Got::None,
        })
    }

    /// SpikerWrite. `src` = the connection's rate-limit key (None = exempt).
    pub fn write(&self, id: &str, v: u32, m: &[Moment], src: Option<IpAddr>, now_ms: u64) -> Result<Got, Refused> {
        let refuse = |r: Refused| {
            self.count(|c| c.refused += 1);
            Err(r)
        };
        match self.get(id)? {
            Got::None => {}
            other => return Ok(other), // written, being written, or tried: whatever list came now
        }
        let bin = id_of(id).ok_or(Refused::Bad)?;
        let (Some(h), Some(e)) = (self.store.header(&bin), self.store.entry(&bin)) else { return refuse(Refused::NotFound) };
        if !list_valid(v, m, h.sets) {
            return refuse(Refused::Bad);
        }
        let Some(ks) = keys(m) else { return refuse(Refused::Bad) };
        let key = job_key(&bin, e.upload);
        let names = h.players.iter().filter(|p| p.aid < 8).map(|p| WireName { seat: p.aid, name: &p.name }).collect();
        let line = serde_json::to_string(&WireWrite { op: "write", key: &key, v, names, m }).map_err(|_| Refused::Bad)?;
        let now = Instant::now();
        let now_us = now_ms.saturating_mul(1000);
        let mut g = self.lock();
        if g.jobs.contains_key(&bin) {
            return Ok(Got::Writing); // another device was faster
        }
        let no = match (g.writer, g.out.get(&bin)) {
            (_, Some((Outcome::Limit, until))) if now < *until => Some(Refused::Limit),
            (Some(Writer::On), _) => None,
            (Some(Writer::Limit), _) => Some(Refused::Limit),
            _ => Some(Refused::Off),
        };
        let no = no.or((g.jobs.len() >= JOBS_MAX).then_some(Refused::Busy));
        if let Some(r) = no {
            drop(g);
            return refuse(r);
        }
        // the source first: one source alone cannot use up the server's hour
        if let Some(k) = src {
            let burst = self.cfg.src_burst;
            if g.src.len() >= TABLE_MAX && !g.src.contains_key(&k) {
                g.src.retain(|_, b| b.0 + (now_us.saturating_sub(b.1) as f64 / 1e6) * (burst / 3600.0) < burst);
            }
            let mut b = g.src.get(&k).copied().unwrap_or((0.0, 0));
            if g.src.len() >= TABLE_MAX && !g.src.contains_key(&k) || !bucket_take(&mut b, now_us, burst, burst / 3600.0) {
                drop(g);
                return refuse(Refused::Limit);
            }
            g.src.insert(k, b);
        }
        if !bucket_take(&mut g.global, now_us, self.cfg.global_burst, self.cfg.global_burst / 3600.0) {
            drop(g);
            return refuse(Refused::Limit);
        }
        let names = h.players.into_iter().map(|p| p.name).collect();
        // the job this match had may have ended since `get` looked: then its lines are there, and the program is not asked again
        // (it would take that for lines that went with their replay, and pay for them a second time)
        if self.store.read_spiker(&bin).is_some() {
            drop(g);
            return self.get(id);
        }
        g.jobs.insert(bin, Job { key, upload: e.upload, names, keys: ks, seats: m.iter().map(Moment::seats).collect(), v, line, since: now, next: now });
        g.woken = true;
        drop(g);
        self.count(|c| c.taken += 1);
        self.wake.notify_all();
        Ok(Got::Writing)
    }

    /// The end of a job without lines. `out` = what later requests hear for a while (None: they may ask again at once).
    fn end(&self, id: &[u8; 32], out: Option<(Outcome, Duration)>) {
        let mut g = self.lock();
        g.jobs.remove(id);
        if let Some((o, keep)) = out {
            let now = Instant::now();
            if g.out.len() >= OUTCOMES_MAX {
                g.out.retain(|_, (_, until)| now < *until);
            }
            if g.out.len() >= OUTCOMES_MAX {
                g.out.clear(); // the program's ledger still knows them
            }
            g.out.insert(*id, (o, now + keep));
        }
    }

    /// A finished match: the lines checked again, stored beside the replay if it is still the same file, and the program told
    /// that it may forget the texts.
    fn finish(&self, id: &[u8; 32], j: &Job, a: &WireAnswer) {
        let mut lines = good_lines(&j.keys, &a.lines, &j.names);
        for l in &mut lines {
            // a speaker who is not in the moment is not named; the line stays
            let seats = j.keys.iter().position(|k| *k == l.k).map_or(0, |i| j.seats[i]);
            l.s = l.s.filter(|s| seats >> s & 1 == 1);
        }
        if lines.is_empty() || !style_ok(&a.style) {
            self.count(|c| c.failed += 1);
            return self.end(id, Some((Outcome::Failed, FAILED_KEEP)));
        }
        let f = LineFile {
            format: FORMAT.into(),
            id: hex(id),
            v: j.v,
            style: a.style.clone(),
            created_unix: crate::replay_store::unix_now(),
            lines,
        };
        let mut b = serde_json::to_vec(&f).unwrap_or_default();
        b.push(b'\n');
        match self.store.write_spiker(id, j.upload, &b) {
            Ok(true) => {
                self.count(|c| c.stored += 1);
                let _ = exchange(&self.cfg, &format!("{{\"op\":\"ack\",\"key\":\"{}\"}}", j.key));
            }
            Ok(false) => {
                // deleted, or replaced by the server's own recording, meanwhile
                self.count(|c| c.gone += 1);
                let _ = exchange(&self.cfg, &format!("{{\"op\":\"ack\",\"key\":\"{}\"}}", j.key));
            }
            Err(e) => {
                // the program keeps the result: a later request gets it without a second paid one
                eprintln!("[spiker] lines not stored: {}", e.kind());
            }
        }
        self.end(id, None);
    }

    /// The thread's sleep: `d`, or not at all when a match was taken since the last one.
    pub fn nap(&self, d: Duration) {
        let mut g = self.wake.wait_timeout_while(self.lock(), d, |g| !g.woken).unwrap_or_else(|e| e.into_inner()).0;
        g.woken = false;
    }

    /// One turn of the thread: the program's state when it is due, then every job that is due. Returns how long to sleep.
    pub fn turn(&self, state_due: &mut Instant) -> Duration {
        let now = Instant::now();
        if now >= *state_due {
            let w = match exchange(&self.cfg, "{\"op\":\"state\"}").map(|a| a.r) {
                Some(r) if r == "on" => Writer::On,
                Some(r) if r == "limit" => Writer::Limit,
                _ => Writer::Off,
            };
            self.set_writer(w);
            *state_due = Instant::now() + STATE_EVERY;
        }
        let due: Vec<([u8; 32], Job)> = {
            let mut g = self.lock();
            let late: Vec<[u8; 32]> = g.jobs.iter().filter(|(_, j)| j.since.elapsed() > JOB_MAX).map(|(id, _)| *id).collect();
            for id in &late {
                g.jobs.remove(id);
            }
            if !late.is_empty() {
                self.count(|c| c.expired += late.len() as u64);
            }
            g.jobs.iter_mut().filter(|(_, j)| j.next <= now).map(|(id, j)| (*id, j.clone())).collect()
        };
        for (id, j) in due {
            if self.store.header(&id).is_none() {
                self.count(|c| c.gone += 1); // the replay went: so does its job
                self.end(&id, None);
                continue;
            }
            let Some(a) = exchange(&self.cfg, &j.line) else {
                // hung, dead or a stranger on the port: this turn is over (one timeout, not one per job); new matches hear "off"
                self.count(|c| c.bad_answers += 1);
                self.set_writer(Writer::Off);
                let next = Instant::now() + 5 * JOB_EVERY;
                *state_due = next;
                for j in self.lock().jobs.values_mut() {
                    j.next = next;
                }
                break;
            };
            match a.r.as_str() {
                "done" => self.finish(&id, &j, &a),
                "failed" => {
                    self.count(|c| c.failed += 1);
                    self.end(&id, Some((Outcome::Failed, FAILED_KEEP)));
                }
                "limit" => {
                    self.set_writer(Writer::Limit);
                    self.end(&id, Some((Outcome::Limit, LIMIT_KEEP)));
                }
                "off" => {
                    self.set_writer(Writer::Off);
                    self.end(&id, None);
                }
                // "writing", "busy" (its own queue is full) or a word of a later version: ask again
                _ => {
                    if let Some(j) = self.lock().jobs.get_mut(&id) {
                        j.next = Instant::now() + JOB_EVERY;
                    }
                }
            }
        }
        let g = self.lock();
        let next = g.jobs.values().map(|j| j.next).min().unwrap_or(*state_due).min(*state_due);
        next.saturating_duration_since(Instant::now()).max(Duration::from_millis(20))
    }

    fn set_writer(&self, w: Writer) {
        let mut g = self.lock();
        if g.writer != Some(w) {
            g.writer = Some(w);
            drop(g);
            eprintln!("[spiker] writer: {}", match w {
                Writer::On => "on",
                Writer::Limit => "limit reached",
                Writer::Off => "off or not reachable",
            });
        }
    }

    /// One line for the boot log.
    pub fn line(&self) -> String {
        format!(
            "spiker=on writer={} list=v{} per-source={}/h all={}/h jobs<={} files={}",
            self.cfg.addr,
            LIST_V,
            self.cfg.src_burst,
            self.cfg.global_burst,
            JOBS_MAX,
            self.store.spiker_files()
        )
    }
}

/// The thread that talks to the program. It ends with the process.
pub fn spawn(sp: Arc<Spiker>) {
    let _ = std::thread::Builder::new().name("blt2-spiker".into()).spawn(move || {
        let mut state_due = Instant::now();
        loop {
            let d = sp.turn(&mut state_due);
            sp.nap(d);
        }
    });
}

// ------------------------------------------------------------------ blt2-server flags

/// The shared secret: a file of 64 hex digits (32 bytes), at most one trailing newline. The error never shows its content.
pub fn read_token(path: &Path) -> Result<Vec<u8>, String> {
    let s = std::fs::read_to_string(path).map_err(|e| format!("{}: {}", path.display(), e.kind()))?;
    let s = s.strip_suffix('\n').unwrap_or(&s);
    if s.len() != 64 {
        return Err(format!("{}: not 64 hex digits", path.display()));
    }
    // the text itself is the HMAC key on both sides (blt2_spiker.py reads the same line)
    crate::util::unhex(s).map(|_| s.as_bytes().to_vec()).ok_or_else(|| format!("{}: not 64 hex digits", path.display()))
}

/// `--spiker IP:PORT` (a loopback address; off when absent) and `--spiker-token FILE`; both need `--replays on` on a dedicated
/// server. Exits with usage text on a bad combination. A token file that cannot be read turns the feature off (None and a
/// line in the log): the game server always starts.
pub fn flags(args: &crate::util::Args, replays: bool, dedicated: bool) -> Option<SpikerConfig> {
    let addr = args.get("--spiker");
    let token = args.get("--spiker-token");
    let addr = match addr.as_deref() {
        None | Some("off") => return None,
        Some(a) => a.parse::<SocketAddr>().ok().filter(|a| a.ip().is_loopback() && a.port() != 0),
    };
    let (Some(addr), Some(token)) = (addr, token) else {
        eprintln!("--spiker takes a loopback IP:PORT (127.0.0.1:26702) or off, with --spiker-token FILE");
        std::process::exit(2);
    };
    if !replays || !dedicated {
        eprintln!("--spiker needs --mode dedicated and --replays on");
        std::process::exit(2);
    }
    match read_token(Path::new(&token)) {
        Ok(token) => Some(SpikerConfig { addr, token, src_burst: SRC_BURST, global_burst: GLOBAL_BURST }),
        Err(e) => {
            eprintln!("[blt2-server] spiker=off (--spiker-token {e})");
            None
        }
    }
}
