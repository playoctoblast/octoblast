//! Per-room event log of `blt2-server` (v2.1, PLAN §8.1 ruling 44; backlog
//! SAHA-1: a field match ended with a connection error that the live server,
//! which keeps only counters, could not explain). Report and schema:
//! `blt2-2.0/docs/SERVER_EVLOG.md`.
//!
//! One JSON record per line, at most [`LINE_MAX`] bytes (`tick_member` and
//! `boot` have longer limits, [`Ev::line_max`]), with fixed leading
//! keys `{"v":1,"t":<unix ms>,"run":"<8 hex>","room":"ODA-007","rr":<relay
//! room or null>,"ev":"<kind>",...}`. Records answer: who dropped when,
//! statue or halt, which L and why, was it a rematch.
//!
//! Observation only. The relay ([`RelayLog`], behind `RelayConfig::evlog`)
//! and the lobby ([`LobbyLog`]) push records into bounded buffers at state
//! transitions (never per datagram); nothing they send, no timer, no
//! sequencer input and no L choice depends on the log. The relay stamps
//! records with its own clock; `server::relay_loop` converts them to unix ms
//! and forwards them over a bounded channel. The server main loop drains
//! both and owns the one [`Sink`] (stdout and/or a size-rotated file, a
//! global line rate and a per-room line cap).
//!
//! Privacy: player names (already `lobby::clean_text`ed) are the only
//! personal data. No record holds an IP, a port, a token, a ticket or
//! ticket id, a session id, chat text or a lobby room name.

use std::collections::{HashMap, HashSet};
use std::io::{self, Write};
use std::path::{Path, PathBuf};

use serde_json::Value;

/// Schema version (the `v` key).
pub const SCHEMA: u32 = 1;
/// Longest line in bytes, without the newline (strings are cut to fit).
pub const LINE_MAX: usize = 512;
/// SLOWLOG: the per-member `tick_member` record (one line per room and
/// window with an array of up to 8 member rows) may be longer.
pub const LINE_MAX_MEMBER: usize = 768;
/// NET-L `--late-log v2`: `late_fill2` / `late_fill_w2` (eight member rows
/// of 12 numbers each, with 7-digit counters of a 12-hour session).
pub const LINE_MAX_LATE2: usize = 1024;
/// CILA2 F-4: the server's `boot` record (one per run) may be this long, so
/// its `limits` text (the limits line, ~500 bytes with `--abuse off`) and
/// the flags after it are never cut (at 512 the live unit's lost
/// everything after "per-IP HELLO off (relay,").
pub const LINE_MAX_BOOT: usize = 2048;
/// The `why` of a `ds_open` is cut to this many chars.
pub const WHY_MAX: usize = 160;
/// Relay-side buffer between two drains by the IO shell (records); more are
/// counted and reported in one `suppressed` line.
pub const RELAY_BUF_MAX: usize = 4096;
/// Lobby-side buffer between two drains by the server main loop.
pub const LOBBY_BUF_MAX: usize = 4096;
/// Channel between the relay thread and the server main loop.
pub const CHANNEL_CAP: usize = 4096;
/// Global line rate of the sink: refill per second and burst (the units'
/// journald default allows 2000 lines per 30 s, about 67/s).
pub const RATE_PER_S: f64 = 50.0;
pub const RATE_BURST: f64 = 500.0;
/// Lines per lobby room, then one `suppressed` line with the count.
pub const ROOM_LINES_MAX: u64 = 2000;
/// `stall` records per member and match; the rest are only counted (in its
/// `rtt` record).
pub const STALLS_LOGGED: u32 = 5;
/// U3I-7 (PLAN §8.1 ruling 53): the periodic measurement lines
/// (`tick_ratio`, one per 10-s window and running match; `tick_round`, one
/// per round boundary) have their own cap per lobby room, outside
/// [`ROOM_LINES_MAX`], so a long party session cannot crowd out the room's
/// other records: 4320 lines = 12 h of windows. CILA2 W6-TICKCAP: each of
/// the two kinds has its own 4320 (they shared one, which the rounds filled
/// after ~7 h); the rest are counted per kind and reported after the room's
/// `room_close` in one `suppressed cap=tick` (`tick_ratio`) and one
/// `suppressed cap=round` (`tick_round`) line. The per-match `tick_match`
/// summary and `l_change` count in the room's general cap.
pub const TICK_LINES_MAX: u64 = 4320;
/// Kinds under [`TICK_LINES_MAX`] (each counted on its own).
pub const KINDS_TICK: &[&str] = &["tick_ratio", "tick_round"];
/// SLOWLOG: `tick_member` (one per window of a running match) has its own
/// cap of [`TICK_LINES_MAX`] per lobby room, counted apart from
/// [`KINDS_TICK`]; the rest are reported in one `suppressed cap=member`.
/// NET-L `--late-log v2`: `late_fill_w2` (one per 10-s window, like
/// `tick_member`) shares that cap and line length.
pub const KINDS_MEMBER: &[&str] = &["tick_member", "late_fill_w2"];

/// Every record kind (`ev`), by source.
pub const KINDS_SERVER: &[&str] = &["boot", "shutdown", "suppressed"];
pub const KINDS_LOBBY: &[&str] = &[
    "room_create",
    "join",
    "leave",
    "host_change",
    "reject",
    "start",
    "start_failed",
    "match_end",
    "room_close",
];
pub const KINDS_RELAY: &[&str] = &[
    "bind",
    "hello_reject",
    "ds_open",
    "l_change",
    "tick_ratio",
    "tick_round",
    "tick_member",
    "tick_match",
    "ds_close",
    "stall",
    "drop",
    "k1_statue",
    "k1_fallback",
    "k1_removed",
    "host_gone",
    "ds_halt",
    "ds_violation",
    "rtt",
];

/// V3-HOSTMIG F2 record kinds (relay: `host_statue`, `host_statue_refused`,
/// `host_statue_end`, `parent_state`), written only for
/// rooms with host migration on, so a relay with the flag off writes exactly
/// what it wrote before stage 2.
pub const KINDS_HOSTMIG: &[&str] = &["host_statue", "host_statue_refused", "host_statue_end", "parent_state"];

/// Stable reject codes of the lobby (never the Turkish text).
pub const REJECT_CODES: &[&str] = &[
    "server_full",
    "ip_cap",
    "not_found",
    "in_game",
    "room_full",
    "no_slot",
    "unauthorized",
    "not_host",
    "not_seated",
];

/// One record before serialisation.
#[derive(Clone, Debug, PartialEq)]
pub struct Ev {
    /// Unix ms (relay records: the relay clock in us until the IO shell
    /// converts them).
    pub t: u64,
    /// Lobby room id (`ODA-007`; a dev room's relay name), never the
    /// lobby room name.
    pub room: Option<String>,
    pub rr: Option<u32>,
    pub ev: &'static str,
    /// Further keys in this order.
    pub f: Vec<(&'static str, Value)>,
}

impl Ev {
    pub fn new(t: u64, room: Option<String>, rr: Option<u32>, ev: &'static str, f: Vec<(&'static str, Value)>) -> Ev {
        Ev { t, room, rr, ev, f }
    }

    /// The longest line of kind `ev` ([`LINE_MAX`]; `tick_member`
    /// [`LINE_MAX_MEMBER`], `boot` [`LINE_MAX_BOOT`]).
    pub fn line_max(ev: &str) -> usize {
        if ev == "late_fill2" || ev == "late_fill_w2" {
            LINE_MAX_LATE2
        } else if KINDS_MEMBER.contains(&ev) {
            LINE_MAX_MEMBER
        } else if ev == "boot" {
            LINE_MAX_BOOT
        } else {
            LINE_MAX
        }
    }

    /// The JSON line (no newline), at most [`LINE_MAX`] bytes: the longest
    /// string value is cut until it fits; as a last resort the extra keys
    /// are replaced by `"cut":true`.
    pub fn line(&self, run: &str) -> String {
        let mut f = self.f.clone();
        let max = Self::line_max(self.ev);
        loop {
            let s = self.render(run, &f);
            if s.len() <= max {
                return s;
            }
            if !cut_longest(&mut f) {
                return self.render(run, &[("cut", Value::Bool(true))]);
            }
        }
    }

    fn render(&self, run: &str, f: &[(&'static str, Value)]) -> String {
        let mut s = String::with_capacity(160);
        s.push_str("{\"v\":");
        s.push_str(&SCHEMA.to_string());
        s.push_str(",\"t\":");
        s.push_str(&self.t.to_string());
        s.push_str(",\"run\":");
        s.push_str(&json_str(&cut_chars(run, 8)));
        s.push_str(",\"room\":");
        match &self.room {
            Some(r) => s.push_str(&json_str(&cut_chars(r, 32))),
            None => s.push_str("null"),
        }
        s.push_str(",\"rr\":");
        match self.rr {
            Some(r) => s.push_str(&r.to_string()),
            None => s.push_str("null"),
        }
        s.push_str(",\"ev\":");
        s.push_str(&json_str(self.ev));
        for (k, v) in f {
            s.push(',');
            s.push_str(&json_str(k));
            s.push(':');
            s.push_str(&serde_json::to_string(v).unwrap_or_else(|_| "null".into()));
        }
        s.push('}');
        s
    }
}

fn json_str(s: &str) -> String {
    serde_json::to_string(s).unwrap_or_else(|_| "\"\"".into())
}

/// The first `max` chars of `s`.
pub fn cut_chars(s: &str, max: usize) -> String {
    s.chars().take(max).collect()
}

/// Cut the longest string value (any depth) to two thirds of its chars;
/// false when no string longer than 2 chars is left.
fn cut_longest(f: &mut [(&'static str, Value)]) -> bool {
    fn longest(v: &Value) -> usize {
        match v {
            Value::String(s) => s.chars().count(),
            Value::Array(a) => a.iter().map(longest).max().unwrap_or(0),
            Value::Object(o) => o.values().map(longest).max().unwrap_or(0),
            _ => 0,
        }
    }
    /// Cut the first string of `n` chars; true when one was cut.
    fn cut(v: &mut Value, n: usize) -> bool {
        match v {
            Value::String(s) if s.chars().count() == n => {
                *s = cut_chars(s, n * 2 / 3);
                true
            }
            Value::Array(a) => a.iter_mut().any(|x| cut(x, n)),
            Value::Object(o) => o.values_mut().any(|x| cut(x, n)),
            _ => false,
        }
    }
    let n = f.iter().map(|(_, v)| longest(v)).max().unwrap_or(0);
    n > 2 && f.iter_mut().any(|(_, v)| cut(v, n))
}

/// A fresh run id: 8 hex digits from the OS random source (one per process).
pub fn new_run_id() -> String {
    let mut b = [0u8; 4];
    crate::util::os_random(&mut b);
    crate::util::hex(&b)
}

// ------------------------------------------------------------------ relay

/// The relay's log state (`Relay::evlog`): the buffer drained by the IO
/// shell and the per-member tallies its records need. Nothing is allocated
/// while `RelayConfig::evlog` is off (the relay never calls in then).
#[derive(Debug, Default)]
pub struct RelayLog {
    buf: Vec<Ev>,
    /// Records lost to a full buffer since the last `take`.
    pub dropped: u64,
    /// (relay room, slot) -> (stalls in this match, longest stall ms)
    stalls: HashMap<(u32, u8), (u32, u32)>,
    /// (relay room, slot) whose `rtt` record is still due (bound, not yet
    /// reported by an abnormal drop or the room's close)
    rtt_due: HashSet<(u32, u8)>,
    /// relay room -> DataSharing opens in it (a second one is a rematch)
    opens: HashMap<u32, u32>,
}

impl RelayLog {
    pub fn push(&mut self, ev: Ev) {
        if self.buf.len() < RELAY_BUF_MAX {
            self.buf.push(ev);
        } else {
            self.dropped += 1;
        }
    }

    /// Records since the last call (relay clock) and the number lost.
    pub fn take(&mut self) -> (Vec<Ev>, u64) {
        (std::mem::take(&mut self.buf), std::mem::take(&mut self.dropped))
    }

    pub fn pending(&self) -> usize {
        self.buf.len()
    }

    /// A member stalled: its count in this match (log the first few).
    pub fn stall(&mut self, rr: u32, slot: u8) -> u32 {
        let e = self.stalls.entry((rr, slot)).or_insert((0, 0));
        e.0 += 1;
        e.0
    }

    /// A stalled member was heard again after `ms` of silence.
    pub fn resumed(&mut self, rr: u32, slot: u8, ms: u32) {
        let e = self.stalls.entry((rr, slot)).or_insert((0, 0));
        e.1 = e.1.max(ms);
    }

    /// (stalls, longest stall ms) of a member in this match.
    pub fn stall_info(&self, rr: u32, slot: u8) -> (u32, u32) {
        self.stalls.get(&(rr, slot)).copied().unwrap_or((0, 0))
    }

    /// A DataSharing session opened in `rr`: a new match for the stall
    /// tallies; returns the number of opens in this relay room.
    pub fn match_open(&mut self, rr: u32) -> u32 {
        self.stalls.retain(|k, _| k.0 != rr);
        let n = self.opens.entry(rr).or_insert(0);
        *n += 1;
        *n
    }

    pub fn bound(&mut self, rr: u32, slot: u8) {
        self.rtt_due.insert((rr, slot));
    }

    /// True once per bind: the member's `rtt` record is due now.
    pub fn rtt_take(&mut self, rr: u32, slot: u8) -> bool {
        self.rtt_due.remove(&(rr, slot))
    }

    /// Slots of `rr` whose `rtt` record is still due (sorted).
    pub fn rtt_due_slots(&self, rr: u32) -> Vec<u8> {
        let mut v: Vec<u8> = self.rtt_due.iter().filter(|k| k.0 == rr).map(|k| k.1).collect();
        v.sort_unstable();
        v
    }

    /// The relay room closed: forget its tallies.
    pub fn forget_room(&mut self, rr: u32) {
        self.stalls.retain(|k, _| k.0 != rr);
        self.rtt_due.retain(|k| k.0 != rr);
        self.opens.remove(&rr);
    }
}

// ------------------------------------------------------------------ lobby

#[derive(Clone, Copy, Debug, Default)]
struct RoomTally {
    poll: u64,
    ready: u64,
    chat: u64,
    starts: u32,
}

/// The lobby's log state (`Lobby::evlog`), drained by the server main loop.
/// Off by default (`on` false: nothing is recorded or allocated).
#[derive(Debug, Default)]
pub struct LobbyLog {
    pub on: bool,
    buf: Vec<Ev>,
    pub dropped: u64,
    /// The request being handled (`create`, `join`, `poll`, ...).
    req: &'static str,
    tally: HashMap<String, RoomTally>,
    /// poll/ready/chat rejects for a room that does not exist (counted,
    /// reported at shutdown).
    pub no_room_rejects: u64,
}

impl LobbyLog {
    pub fn enabled() -> LobbyLog {
        LobbyLog {
            on: true,
            ..Default::default()
        }
    }

    pub fn push(&mut self, room: Option<&str>, rr: Option<u32>, ev: &'static str, f: Vec<(&'static str, Value)>) {
        self.push_at(crate::util::unix_ms(), room, rr, ev, f);
    }

    /// `push` with the record's time given (unix ms): CILA2 W1-F-PRUNESTAMP,
    /// a `leave` for a timeout is stamped with the member's last contact,
    /// not with the prune that noticed it (up to `stale_secs` later).
    pub fn push_at(&mut self, t_ms: u64, room: Option<&str>, rr: Option<u32>, ev: &'static str, f: Vec<(&'static str, Value)>) {
        if !self.on {
            return;
        }
        if self.buf.len() < LOBBY_BUF_MAX {
            self.buf.push(Ev::new(t_ms, room.map(|s| s.to_string()), rr, ev, f));
        } else {
            self.dropped += 1;
        }
    }

    pub fn take(&mut self) -> (Vec<Ev>, u64) {
        (std::mem::take(&mut self.buf), std::mem::take(&mut self.dropped))
    }

    pub fn set_req(&mut self, req: &'static str) {
        self.req = req;
    }

    /// A refused request: poll/ready/chat are only counted (reported in the
    /// room's `room_close`), everything else is a `reject` record. `room` is
    /// set only for an existing room.
    pub fn reject(&mut self, room: Option<&str>, rr: Option<u32>, code: &'static str) {
        if !self.on {
            return;
        }
        let req = self.req;
        if matches!(req, "poll" | "ready" | "chat") {
            match room {
                Some(r) => {
                    if let Some(t) = self.tally_mut(r) {
                        match req {
                            "poll" => t.poll += 1,
                            "ready" => t.ready += 1,
                            _ => t.chat += 1,
                        }
                    }
                }
                None => self.no_room_rejects += 1,
            }
            return;
        }
        self.push(room, rr, "reject", vec![("code", code.into()), ("req", req.into())]);
    }

    pub fn started(&mut self, room: &str) {
        if let Some(t) = self.tally_mut(room) {
            t.starts += 1;
        }
    }

    fn tally_mut(&mut self, room: &str) -> Option<&mut RoomTally> {
        if !self.tally.contains_key(room) && self.tally.len() >= 1024 {
            return None;
        }
        Some(self.tally.entry(room.to_string()).or_default())
    }

    /// `room_close`: why, starts, and the counted rejects.
    pub fn room_close(&mut self, room: &str, why: &'static str) {
        if !self.on {
            return;
        }
        let t = self.tally.remove(room).unwrap_or_default();
        self.push(
            Some(room),
            None,
            "room_close",
            vec![
                ("why", why.into()),
                ("starts", t.starts.into()),
                ("rejects", serde_json::json!({"poll": t.poll, "ready": t.ready, "chat": t.chat})),
            ],
        );
    }
}

// ------------------------------------------------------------------ sink

/// A file with size rotation: `path` plus `path.1` .. `path.(keep-1)`
/// (oldest last); each at most `max_bytes`.
pub struct RotFile {
    path: PathBuf,
    max_bytes: u64,
    keep: usize,
    w: Option<io::BufWriter<std::fs::File>>,
    size: u64,
}

impl RotFile {
    pub fn open(path: &Path, max_bytes: u64, keep: usize) -> io::Result<RotFile> {
        let f = std::fs::OpenOptions::new().create(true).append(true).open(path)?;
        let size = f.metadata().map(|m| m.len()).unwrap_or(0);
        Ok(RotFile {
            path: path.to_path_buf(),
            max_bytes: max_bytes.max(LINE_MAX as u64 + 1),
            keep: keep.clamp(1, 64),
            w: Some(io::BufWriter::new(f)),
            size,
        })
    }

    fn rotated(&self, i: usize) -> PathBuf {
        let mut p = self.path.clone().into_os_string();
        p.push(format!(".{}", i));
        PathBuf::from(p)
    }

    fn rotate(&mut self) -> io::Result<()> {
        if let Some(mut w) = self.w.take() {
            w.flush()?;
        }
        if self.keep == 1 {
            std::fs::remove_file(&self.path).or_else(|e| if e.kind() == io::ErrorKind::NotFound { Ok(()) } else { Err(e) })?;
        } else {
            let last = self.rotated(self.keep - 1);
            if last.exists() {
                std::fs::remove_file(&last)?;
            }
            for i in (1..self.keep - 1).rev() {
                let from = self.rotated(i);
                if from.exists() {
                    std::fs::rename(&from, self.rotated(i + 1))?;
                }
            }
            std::fs::rename(&self.path, self.rotated(1))?;
        }
        let f = std::fs::OpenOptions::new().create(true).append(true).open(&self.path)?;
        self.w = Some(io::BufWriter::new(f));
        self.size = 0;
        Ok(())
    }

    /// Append one line (`line` without its newline).
    pub fn write_line(&mut self, line: &str) -> io::Result<()> {
        let n = line.len() as u64 + 1;
        if self.size > 0 && self.size + n > self.max_bytes {
            self.rotate()?;
        }
        let w = self.w.as_mut().ok_or_else(|| io::Error::other("closed"))?;
        w.write_all(line.as_bytes())?;
        w.write_all(b"\n")?;
        self.size += n;
        Ok(())
    }

    pub fn flush(&mut self) -> io::Result<()> {
        match self.w.as_mut() {
            Some(w) => w.flush(),
            None => Ok(()),
        }
    }
}

/// The one writer (server main loop): stdout and/or a rotated file, a
/// global token bucket and a per-room line cap. A file IO error disables
/// the file sink with one warning on stderr.
pub struct Sink {
    pub run: String,
    out: Option<Box<dyn Write + Send>>,
    file: Option<RotFile>,
    bucket: (f64, u64),
    rate_dropped: u64,
    /// When the current rate-limited episode began (unix ms).
    rate_since: u64,
    room_lines: HashMap<String, u64>,
    room_dropped: HashMap<String, u64>,
    /// U3I-7: `tick_ratio` lines per room, and those the tick cap dropped.
    tick_lines: HashMap<String, u64>,
    tick_dropped: HashMap<String, u64>,
    /// CILA2 W6-TICKCAP: the same for `tick_round` (a cap of its own).
    round_lines: HashMap<String, u64>,
    round_dropped: HashMap<String, u64>,
    /// SLOWLOG: `KINDS_MEMBER` lines per room, and those the cap dropped.
    member_lines: HashMap<String, u64>,
    member_dropped: HashMap<String, u64>,
    pub tick_max: u64,
    /// Lines written (to any sink).
    pub lines: u64,
    pub per_s: f64,
    pub burst: f64,
    pub room_max: u64,
}

impl Sink {
    /// `out`: stdout (or any writer, tests); `file`: the rotated file.
    pub fn new(run: String, out: Option<Box<dyn Write + Send>>, file: Option<RotFile>) -> Sink {
        Sink {
            run,
            out,
            file,
            bucket: (0.0, 0),
            rate_dropped: 0,
            rate_since: 0,
            room_lines: HashMap::new(),
            room_dropped: HashMap::new(),
            tick_lines: HashMap::new(),
            tick_dropped: HashMap::new(),
            round_lines: HashMap::new(),
            round_dropped: HashMap::new(),
            member_lines: HashMap::new(),
            member_dropped: HashMap::new(),
            tick_max: TICK_LINES_MAX,
            lines: 0,
            per_s: RATE_PER_S,
            burst: RATE_BURST,
            room_max: ROOM_LINES_MAX,
        }
    }

    pub fn active(&self) -> bool {
        self.out.is_some() || self.file.is_some()
    }

    fn emit(&mut self, ev: &Ev) {
        let line = ev.line(&self.run);
        if let Some(o) = self.out.as_mut() {
            let _ = writeln!(o, "{}", line);
        }
        if let Some(f) = self.file.as_mut() {
            if let Err(e) = f.write_line(&line) {
                eprintln!("[blt2-server] event log file disabled after an IO error: {}", e);
                self.file = None;
            }
        }
        self.lines += 1;
    }

    /// One record through the caps. `boot`, `shutdown` and `suppressed`
    /// lines pass unchecked; a `room_close` passes the room cap and then
    /// reports what the room lost to it.
    pub fn write(&mut self, ev: &Ev) {
        if KINDS_SERVER.contains(&ev.ev) {
            self.emit(ev);
            return;
        }
        let closing = ev.ev == "room_close";
        let tick = KINDS_TICK.contains(&ev.ev);
        let member = KINDS_MEMBER.contains(&ev.ev);
        if let Some(room) = ev.room.as_deref() {
            if member {
                let tracked = self.member_lines.contains_key(room) || self.member_lines.len() < 4096;
                if tracked {
                    let n = self.member_lines.entry(room.to_string()).or_insert(0);
                    if *n >= self.tick_max {
                        *self.member_dropped.entry(room.to_string()).or_insert(0) += 1;
                        return;
                    }
                    *n += 1;
                }
            } else if tick {
                // U3I-7: the measurement lines have their own cap; CILA2
                // W6-TICKCAP: one per kind (`tick_round` apart from `tick_ratio`)
                let (lines, dropped) = if ev.ev == "tick_round" {
                    (&mut self.round_lines, &mut self.round_dropped)
                } else {
                    (&mut self.tick_lines, &mut self.tick_dropped)
                };
                let tracked = lines.contains_key(room) || lines.len() < 4096;
                if tracked {
                    let n = lines.entry(room.to_string()).or_insert(0);
                    if *n >= self.tick_max {
                        *dropped.entry(room.to_string()).or_insert(0) += 1;
                        return;
                    }
                    *n += 1;
                }
            } else if !closing {
                let tracked = self.room_lines.contains_key(room) || self.room_lines.len() < 4096;
                if tracked {
                    let n = self.room_lines.entry(room.to_string()).or_insert(0);
                    if *n >= self.room_max {
                        *self.room_dropped.entry(room.to_string()).or_insert(0) += 1;
                        return;
                    }
                    *n += 1;
                }
            }
        }
        let now_us = ev.t.saturating_mul(1000).max(1);
        if !crate::util::bucket_take(&mut self.bucket, now_us, self.burst, self.per_s) {
            if self.rate_dropped == 0 {
                self.rate_since = ev.t;
            }
            self.rate_dropped += 1;
        } else {
            // one `suppressed` per episode: once the bucket has recovered
            // (half full), or every 10 s while the overload lasts
            let recovered = self.bucket.0 >= self.burst / 2.0;
            if self.rate_dropped > 0 && (recovered || ev.t >= self.rate_since + 10_000) {
                let n = std::mem::take(&mut self.rate_dropped);
                self.emit(&suppressed(ev.t, None, "rate", n));
                self.rate_since = ev.t;
            }
            self.emit(ev);
        }
        if closing {
            if let Some(room) = ev.room.as_deref() {
                self.room_lines.remove(room);
                self.tick_lines.remove(room);
                self.round_lines.remove(room);
                self.member_lines.remove(room);
                if let Some(n) = self.room_dropped.remove(room) {
                    self.emit(&suppressed(ev.t, Some(room), "room", n));
                }
                if let Some(n) = self.tick_dropped.remove(room) {
                    self.emit(&suppressed(ev.t, Some(room), "tick", n));
                }
                if let Some(n) = self.round_dropped.remove(room) {
                    self.emit(&suppressed(ev.t, Some(room), "round", n));
                }
                if let Some(n) = self.member_dropped.remove(room) {
                    self.emit(&suppressed(ev.t, Some(room), "member", n));
                }
            }
        }
    }

    /// Report what the caps still hold back (shutdown).
    pub fn finish(&mut self, t: u64) {
        let mut rooms: Vec<(String, u64)> = self.room_dropped.drain().collect();
        rooms.sort();
        for (room, n) in rooms {
            self.emit(&suppressed(t, Some(&room), "room", n));
        }
        let mut rooms: Vec<(String, u64)> = self.tick_dropped.drain().collect();
        rooms.sort();
        for (room, n) in rooms {
            self.emit(&suppressed(t, Some(&room), "tick", n));
        }
        let mut rooms: Vec<(String, u64)> = self.round_dropped.drain().collect();
        rooms.sort();
        for (room, n) in rooms {
            self.emit(&suppressed(t, Some(&room), "round", n));
        }
        let mut rooms: Vec<(String, u64)> = self.member_dropped.drain().collect();
        rooms.sort();
        for (room, n) in rooms {
            self.emit(&suppressed(t, Some(&room), "member", n));
        }
        if self.rate_dropped > 0 {
            let n = std::mem::take(&mut self.rate_dropped);
            self.emit(&suppressed(t, None, "rate", n));
        }
        self.flush();
    }

    pub fn flush(&mut self) {
        if let Some(o) = self.out.as_mut() {
            let _ = o.flush();
        }
        if let Some(f) = self.file.as_mut() {
            if let Err(e) = f.flush() {
                eprintln!("[blt2-server] event log file disabled after an IO error: {}", e);
                self.file = None;
            }
        }
    }
}

/// A `suppressed` record: `n` lines lost to `cap` (`rate`, `room`, `tick`,
/// `round`, `member`, `relay_buffer`, `lobby_buffer`).
pub fn suppressed(t: u64, room: Option<&str>, cap: &'static str, n: u64) -> Ev {
    Ev::new(t, room.map(|s| s.to_string()), None, "suppressed", vec![("cap", cap.into()), ("n", n.into())])
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn leading_keys_and_cap() {
        let e = Ev::new(1_700_000_000_123, Some("ODA-007".into()), Some(3), "join", vec![("slot", 2.into()), ("name", "Ali".into())]);
        assert_eq!(
            e.line("0a1b2c3d"),
            r#"{"v":1,"t":1700000000123,"run":"0a1b2c3d","room":"ODA-007","rr":3,"ev":"join","slot":2,"name":"Ali"}"#
        );
        let long = "\u{1F4A3}".repeat(400);
        let e = Ev::new(1, None, None, "ds_open", vec![("why", long.clone().into()), ("aids", serde_json::json!([0, 1, 2]))]);
        let l = e.line("00000000");
        assert!(l.len() <= LINE_MAX, "{}", l.len());
        let v: Value = serde_json::from_str(&l).unwrap();
        assert_eq!(v["aids"], serde_json::json!([0, 1, 2]));
        assert!(v["why"].as_str().unwrap().starts_with("\u{1F4A3}"));
    }

    #[derive(Clone, Default)]
    struct Buf(std::sync::Arc<std::sync::Mutex<Vec<u8>>>);

    impl Write for Buf {
        fn write(&mut self, b: &[u8]) -> io::Result<usize> {
            self.0.lock().unwrap().extend_from_slice(b);
            Ok(b.len())
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    impl Buf {
        fn lines(&self) -> Vec<Value> {
            let b = self.0.lock().unwrap();
            String::from_utf8_lossy(&b).lines().map(|l| serde_json::from_str(l).unwrap()).collect()
        }
    }

    /// CILA2 W6-TICKCAP: `tick_round` and `tick_ratio` are capped apart. A
    /// room that filled the round cap still writes its windows (with one
    /// shared cap the rounds of a long session took the windows' place), and
    /// each kind reports its own `suppressed` line at the room's close.
    #[test]
    fn tick_round_and_tick_ratio_are_capped_apart() {
        let mem = Buf::default();
        let mut s = Sink::new("0a1b2c3d".into(), Some(Box::new(mem.clone())), None);
        s.per_s = 1e9;
        let t0 = 1_760_000_000_000u64;
        let ev = |t: u64, kind: &'static str| Ev::new(t, Some("ODA-001".into()), Some(1), kind, vec![("ds", 1.into())]);
        for i in 0..TICK_LINES_MAX + 30 {
            s.write(&ev(t0 + i, "tick_round"));
        }
        for i in 0..TICK_LINES_MAX + 7 {
            s.write(&ev(t0 + 10_000 + i, "tick_ratio"));
        }
        s.write(&ev(t0 + 20_000, "room_close"));
        let out = mem.lines();
        let n = |k: &str| out.iter().filter(|v| v["ev"] == k).count() as u64;
        assert_eq!((n("tick_round"), n("tick_ratio")), (TICK_LINES_MAX, TICK_LINES_MAX));
        let sup: Vec<&Value> = out.iter().filter(|v| v["ev"] == "suppressed").collect();
        assert_eq!(sup.len(), 2, "{:?}", sup);
        assert!(sup.iter().any(|v| v["cap"] == "round" && v["n"] == 30), "{:?}", sup);
        assert!(sup.iter().any(|v| v["cap"] == "tick" && v["n"] == 7), "{:?}", sup);
        // the keys of a `suppressed` line are unchanged (cap, n)
        assert!(sup.iter().all(|v| v.as_object().unwrap().len() == 8));
    }

    /// CILA2 F-4: the boot record keeps its whole `limits` text (the live
    /// unit's `--abuse off` line is ~500 bytes; at 512 it was cut).
    #[test]
    fn boot_record_is_not_cut() {
        let limits = "x".repeat(900);
        let e = Ev::new(1, None, None, "boot", vec![("mode", "dedicated".into()), ("limits", limits.clone().into()), ("version", "3.1".into())]);
        let l = e.line("00000000");
        assert!(l.len() > LINE_MAX && l.len() <= LINE_MAX_BOOT, "{}", l.len());
        let v: Value = serde_json::from_str(&l).unwrap();
        assert_eq!(v["limits"].as_str().unwrap(), limits);
        assert_eq!(v["version"], "3.1");
        // other kinds keep 512
        let e = Ev::new(1, None, None, "ds_open", vec![("why", limits.into())]);
        assert!(e.line("00000000").len() <= LINE_MAX);
    }
}
