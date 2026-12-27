//! EVT-SRV (3.5, ruling 164; docs/v35/EVT-SRV.md): the dedicated server's event calendar.
//!
//! Upcoming game nights: a title, a start time (UTC seconds), a room name, a short text, the creator's display name and
//! the devices' answers (a display name + yes / no). Anyone who reaches the lobby may create an event (owner, s39), so
//! every input is bounded and every write is rate-limited (§4 of the report: the caps and their tests). The device that
//! created an event proves it with the random owner token the server returned at creation (only its SHA-256 is kept);
//! a device's answer is keyed by a random per-installation key the app sends (only a per-event 128-bit hash of it is
//! kept, so two events' answers cannot be linked on disk). Nothing stored is an address, a MAC or a device identifier.
//! The owner lists and deletes from the kit (`etkinlik_sil.sh`): it reads the plain listing `events.txt` and drops a
//! command file into `admin/`, which the maintenance thread applies within ~2 s.
//!
//! Disk: `<dir>/events.json` (the calendar, one JSON document, written atomically: a temporary file, fsync, rename,
//! folder fsync) and `<dir>/events.txt` (the listing, same way); `<dir>/admin/` (the owner's command files). A torn or
//! foreign `events.json` is moved aside (`events.json.bad-<unix>`) and the calendar starts empty; a stored entry that
//! breaks a bound is dropped (counted). Worst case at the caps: report §4 (measured by `tests/events.rs`).

use std::collections::HashMap;
use std::fs;
use std::io::{self, Read, Write};
use std::net::IpAddr;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde::{Deserialize, Serialize};

use crate::proto::lobby::{EventAnswer, EventAnswerReq, EventAnswerView, EventView};

// ------------------------------------------------------------------ the bounds (all stay on with --abuse off)

/// Title length (Unicode scalar values, after cleaning); must not be empty.
pub const TITLE_MAX: usize = 40;
/// Room name length (may be empty).
pub const ROOM_MAX: usize = 32;
/// Description length (may be empty; one line).
pub const TEXT_MAX: usize = 200;
/// Creator and answer names: the lobby's player-name rule (10, no leading `[`); must not be empty.
pub const NAME_MAX: usize = crate::lobby::PLAYER_NAME_CAP;
/// Events per ListEvents page (the worst-case page stays below the lobby's 32 KiB response cap: tests/events.rs).
pub const PAGE_ITEMS: usize = 6;
/// Events on the server (`--events-max`, 1..=256).
pub const EVENTS_MAX_DEFAULT: usize = 64;
pub const EVENTS_MAX_BOUND: usize = 256;
/// Answers per event.
pub const ANSWERS_MAX: usize = 32;
/// Live events one source (IPv4 address or IPv6 /64) created since the server started.
pub const ACTIVE_PER_SOURCE_MAX: usize = 8;
/// Events one source may create per UTC day.
pub const CREATES_PER_SOURCE_DAY: u32 = 4;
/// Sources the per-day table tracks at once (a full table of today's sources refuses new creators: EVENT_LIMIT).
pub const DAY_TABLE_MAX: usize = 4096;
/// A start time may be at most this far ahead ...
pub const AHEAD_SECS: u64 = 90 * 86_400;
/// ... and at most this far in the past (device clocks drift).
pub const PAST_SLACK_SECS: u64 = 300;
/// An event is listed until this long after its start, then swept.
pub const KEEP_AFTER_SECS: u64 = 6 * 3600;
/// Writes (create, edit, delete, answer) per source: burst and refill per second.
pub const WRITE_BURST: f64 = 10.0;
pub const WRITE_PER_S: f64 = 1.0 / 6.0;
/// Writes on the whole server (each one rewrites the file).
pub const GLOBAL_WRITE_BURST: f64 = 30.0;
pub const GLOBAL_WRITE_PER_S: f64 = 2.0;
/// The calendar file is never read beyond this (the caps keep it far below: tests/events.rs).
pub const FILE_MAX: u64 = 1 << 20;
/// Owner command files applied per poll.
pub const ADMIN_PER_POLL: usize = 64;
/// How often the maintenance thread applies command files / sweeps.
pub const ADMIN_POLL_SECS: u64 = 2;
pub const SWEEP_SECS: u64 = 60;

pub const FILE_NAME: &str = "events.json";
pub const LIST_NAME: &str = "events.txt";
pub const ADMIN_DIR: &str = "admin";
pub const FORMAT: &str = "blt2-events 1";
/// Owner command file names in `admin/`.
pub const ADMIN_DELETE_PREFIX: &str = "sil.";
pub const ADMIN_DELETE_ALL: &str = "hepsini-sil";

// ------------------------------------------------------------------ text cleaning (shared with the C++ wire code)

/// Characters that never reach the file, the lists or the owner's terminal: C0/C1 controls (newlines, tabs, ESC, NUL...),
/// the soft hyphen, the bidi marks, embeddings, overrides and isolates, zero-width characters, the line and paragraph
/// separators, word joiners and invisible operators, the BOM, the interlinear annotation characters and the tag block.
/// The same list is in app20/app/events/event_wire.cpp (vectors: tests/golden/events_clean.txt).
pub fn is_dropped(c: char) -> bool {
    let u = c as u32;
    u < 0x20
        || (0x7F..=0x9F).contains(&u)
        || u == 0xAD
        || u == 0x061C
        || u == 0x180E
        || (0x200B..=0x200F).contains(&u)
        || (0x2028..=0x202E).contains(&u)
        || (0x2060..=0x206F).contains(&u)
        || u == 0xFEFF
        || (0xFFF9..=0xFFFB).contains(&u)
        || (0xE0000..=0xE007F).contains(&u)
}

/// The spaces that are trimmed at both ends (inner spaces stay).
pub fn is_space(c: char) -> bool {
    matches!(c as u32, 0x20 | 0xA0 | 0x1680 | 0x2000..=0x200A | 0x202F | 0x205F | 0x3000)
}

fn clean_with(s: &str, max: usize, lead: impl Fn(char) -> bool) -> String {
    let mut out: Vec<char> = Vec::with_capacity(max.min(64));
    let mut started = false;
    for c in s.chars() {
        if is_dropped(c) {
            continue;
        }
        if !started {
            if lead(c) {
                continue;
            }
            started = true;
        }
        if out.len() == max {
            break;
        }
        out.push(c);
    }
    while out.last().is_some_and(|c| is_space(*c)) {
        out.pop();
    }
    out.into_iter().collect()
}

/// A title, room name or text as stored: dropped characters out, spaces trimmed at both ends, at most `max` characters
/// (Unicode scalar values) counted after the leading spaces.
pub fn clean_text(s: &str, max: usize) -> String {
    clean_with(s, max, is_space)
}

/// A display name as stored: as [`clean_text`] at [`NAME_MAX`], and leading `[` dropped too (SEC1-19: no name looks
/// like a system line).
pub fn clean_name(s: &str) -> String {
    clean_with(s, NAME_MAX, |c| is_space(c) || c == '[')
}

fn hex_ok(s: &str, n: usize) -> bool {
    s.len() == n && s.bytes().all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}
/// An event id: 16 lower-case hex digits.
pub fn id_ok(s: &str) -> bool {
    hex_ok(s, 16)
}
/// An owner token or a device's answer key: 32 lower-case hex digits.
pub fn secret_ok(s: &str) -> bool {
    hex_ok(s, 32)
}

/// What the file keeps of an owner token.
pub fn owner_hash(id: &str, token: &str) -> String {
    crate::util::hex(&crate::lobby_chan::sha256(&[b"blt2-evt-owner 1", id.as_bytes(), token.as_bytes()]))
}
/// What the file keeps of a device's answer key (per event: two events' answers of one device do not match).
pub fn answer_key(id: &str, key: &str) -> String {
    crate::util::hex(&crate::lobby_chan::sha256(&[b"blt2-evt-att 1", id.as_bytes(), key.as_bytes()])[..16])
}

fn ct_eq(a: &str, b: &str) -> bool {
    let (a, b) = (a.as_bytes(), b.as_bytes());
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |x, (p, q)| x | (p ^ q)) == 0
}

// ------------------------------------------------------------------ stored form

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
struct StoredAnswer {
    /// answer_key(id, key)
    k: String,
    name: String,
    answer: EventAnswer,
    /// first answer (unix seconds)
    t: u64,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
struct StoredEvent {
    id: String,
    title: String,
    start_unix: u64,
    room: String,
    text: String,
    creator: String,
    created_unix: u64,
    rev: u32,
    /// owner_hash(id, token)
    owner: String,
    answers: Vec<StoredAnswer>,
}

#[derive(Serialize, Deserialize)]
struct Image {
    format: String,
    events: Vec<StoredEvent>,
}

/// An event in memory: the stored form and (memory only, never written, lost at a restart) the source that created it.
#[derive(Clone)]
struct Live {
    e: StoredEvent,
    source: Option<IpAddr>,
}

// ------------------------------------------------------------------ the store

#[derive(Debug, Clone)]
pub struct EventsConfig {
    pub dir: PathBuf,
    pub max_events: usize,
    pub answers_max: usize,
    pub active_per_source: usize,
    pub creates_per_day: u32,
    pub day_table_max: usize,
    pub write_burst: f64,
    pub write_per_s: f64,
    pub global_burst: f64,
    pub global_per_s: f64,
    /// fsync the file and the folder at every write (always on in the server; the cap-filling tests turn it off to
    /// write thousands of times in seconds)
    pub fsync: bool,
    /// one stderr line per change (`[events] created <id> (events=N answers=M)`: ids and counts only, no names, no
    /// texts, no addresses); the server turns it on
    pub log: bool,
}

impl EventsConfig {
    pub fn new(dir: PathBuf) -> Self {
        EventsConfig {
            dir,
            max_events: EVENTS_MAX_DEFAULT,
            answers_max: ANSWERS_MAX,
            active_per_source: ACTIVE_PER_SOURCE_MAX,
            creates_per_day: CREATES_PER_SOURCE_DAY,
            day_table_max: DAY_TABLE_MAX,
            write_burst: WRITE_BURST,
            write_per_s: WRITE_PER_S,
            global_burst: GLOBAL_WRITE_BURST,
            global_per_s: GLOBAL_WRITE_PER_S,
            fsync: true,
            log: false,
        }
    }
}

/// Why a request was refused (the lobby maps each to an `EVENT_*` code).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EvtErr {
    /// a field breaks the format (id, token, key, an empty title or name)
    Bad,
    /// the start time is in the past or more than 90 days ahead
    Time,
    NotFound,
    /// wrong owner token
    Denied,
    /// the calendar holds max_events
    Full,
    /// the event holds answers_max answers
    AnswersFull,
    /// this source created too many events (per day, or live at once)
    Limit,
    /// too many writes (this source or the whole server), or the file could not be written
    Busy,
}

#[derive(Default)]
pub struct EventCounters {
    pub lists: AtomicU64,
    pub created: AtomicU64,
    pub edited: AtomicU64,
    pub deleted: AtomicU64,
    pub answered: AtomicU64,
    pub withdrawn: AtomicU64,
    pub swept: AtomicU64,
    pub admin_deleted: AtomicU64,
    pub refused_bad: AtomicU64,
    pub refused_time: AtomicU64,
    pub refused_full: AtomicU64,
    pub refused_answers_full: AtomicU64,
    pub refused_limit: AtomicU64,
    pub refused_busy: AtomicU64,
    pub denied: AtomicU64,
    pub not_found: AtomicU64,
    pub write_errors: AtomicU64,
    pub bad_file: AtomicU64,
    pub dropped_at_load: AtomicU64,
    pub tmp_removed: AtomicU64,
}

fn inc(c: &AtomicU64) {
    c.fetch_add(1, Ordering::Relaxed);
}

struct State {
    /// sorted by (start_unix, created_unix, id)
    events: Vec<Live>,
    /// source -> (UTC day, events created that day)
    day: HashMap<IpAddr, (u64, u32)>,
    src_rate: crate::util::RateTable,
    global: (f64, u64),
}

pub struct EventStore {
    pub cfg: EventsConfig,
    st: Mutex<State>,
    tmp_seq: AtomicU64,
    pub counters: EventCounters,
}

impl std::fmt::Debug for EventStore {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        let (n, a) = self.usage();
        write!(f, "event_store::EventStore {{ events: {}, answers: {} }}", n, a)
    }
}

pub fn unix_now_ms() -> u64 {
    crate::util::unix_ms()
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
    // an existing folder (systemd's StateDirectory is 0755 by default) is made private too
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(p, fs::Permissions::from_mode(0o700))?;
    }
    Ok(())
}

/// The fields of a create / edit after cleaning.
struct Fields {
    title: String,
    start_unix: u64,
    room: String,
    text: String,
    name: String,
}

fn fields(title: &str, start_unix: u64, room: &str, text: &str, name: &str) -> Result<Fields, EvtErr> {
    let f = Fields {
        title: clean_text(title, TITLE_MAX),
        start_unix,
        room: clean_text(room, ROOM_MAX),
        text: clean_text(text, TEXT_MAX),
        name: clean_name(name),
    };
    if f.title.is_empty() || f.name.is_empty() {
        return Err(EvtErr::Bad);
    }
    Ok(f)
}

fn in_window(start: u64, now: u64) -> bool {
    start.saturating_add(PAST_SLACK_SECS) >= now && start <= now.saturating_add(AHEAD_SECS)
}

fn expired(e: &StoredEvent, now: u64) -> bool {
    e.start_unix.saturating_add(KEEP_AFTER_SECS) <= now
}

fn sort(v: &mut [Live]) {
    v.sort_by(|a, b| (a.e.start_unix, a.e.created_unix, &a.e.id).cmp(&(b.e.start_unix, b.e.created_unix, &b.e.id)));
}

/// `maybe` = the asker knows the answer "maybe" (EVT-BELKI). When it does not (an older app) the "maybe" answers are
/// left out, so such an app never reads a word it cannot parse and never counts a maybe as a yes or a no.
fn view(e: &StoredEvent, key: Option<&str>, maybe: bool) -> EventView {
    let mine = key.map(|k| answer_key(&e.id, k));
    EventView {
        id: e.id.clone(),
        title: e.title.clone(),
        start_unix: e.start_unix,
        room: e.room.clone(),
        text: e.text.clone(),
        creator: e.creator.clone(),
        created_unix: e.created_unix,
        rev: e.rev,
        answers: e
            .answers
            .iter()
            .filter(|a| maybe || a.answer != EventAnswer::Maybe)
            .map(|a| EventAnswerView { name: a.name.clone(), answer: a.answer, me: mine.as_deref().is_some_and(|m| ct_eq(m, &a.k)) })
            .collect(),
    }
}

/// `YYYY-MM-DD HH:MM` (UTC) of unix seconds (civil-from-days, H. Hinnant).
pub fn utc_text(t: u64) -> String {
    let days = (t / 86_400) as i64;
    let sod = t % 86_400;
    let z = days + 719_468;
    let era = z.div_euclid(146_097);
    let doe = z.rem_euclid(146_097);
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 };
    format!("{:04}-{:02}-{:02} {:02}:{:02}", y, m, d, sod / 3600, (sod / 60) % 60)
}

/// One stored entry checked and cleaned again (the file may be foreign or hand-edited); None = dropped.
fn checked(mut e: StoredEvent, answers_max: usize) -> Option<(StoredEvent, bool)> {
    if !id_ok(&e.id) || !hex_ok(&e.owner, 64) {
        return None;
    }
    let before = e.clone();
    e.title = clean_text(&e.title, TITLE_MAX);
    e.room = clean_text(&e.room, ROOM_MAX);
    e.text = clean_text(&e.text, TEXT_MAX);
    e.creator = clean_name(&e.creator);
    if e.title.is_empty() || e.creator.is_empty() {
        return None;
    }
    let mut seen: Vec<String> = Vec::new();
    e.answers.retain_mut(|a| {
        a.name = clean_name(&a.name);
        let ok = hex_ok(&a.k, 32) && !a.name.is_empty() && !seen.contains(&a.k) && seen.len() < answers_max;
        if ok {
            seen.push(a.k.clone());
        }
        ok
    });
    e.rev = e.rev.max(1);
    let changed = e != before;
    Some((e, changed))
}

impl EventStore {
    /// Open (create) the folder, remove leftover temporary files, load the calendar (a torn or foreign file is moved
    /// aside), drop what breaks a bound, sweep, apply waiting owner commands, write the listing.
    pub fn open(cfg: EventsConfig) -> io::Result<Arc<EventStore>> {
        mkdir_private(&cfg.dir)?;
        mkdir_private(&cfg.dir.join(ADMIN_DIR))?;
        let s = Arc::new(EventStore {
            st: Mutex::new(State {
                events: Vec::new(),
                day: HashMap::new(),
                src_rate: crate::util::RateTable::new(crate::lobby::ABUSE_TABLE_SLOTS, cfg.write_burst, cfg.write_per_s),
                global: (0.0, 0),
            }),
            cfg,
            tmp_seq: AtomicU64::new(0),
            counters: EventCounters::default(),
        });
        if let Ok(rd) = fs::read_dir(&s.cfg.dir) {
            for e in rd.flatten() {
                let n = e.file_name().to_string_lossy().into_owned();
                let ours = n.starts_with(&format!(".{}.", FILE_NAME)) || n.starts_with(&format!(".{}.", LIST_NAME));
                if ours && n.ends_with(".tmp") && fs::remove_file(e.path()).is_ok() {
                    inc(&s.counters.tmp_removed);
                }
            }
        }
        let now = unix_now_ms() / 1000;
        let (events, rewrite) = s.load(now);
        {
            let mut st = s.st.lock().unwrap();
            st.events = events;
            if rewrite {
                if let Err(e) = s.save(&st.events) {
                    inc(&s.counters.write_errors);
                    eprintln!("[events] write error at start: {}", e);
                }
            }
        }
        s.sweep(now);
        s.poll_admin();
        let st = s.st.lock().unwrap();
        let _ = s.write_listing(&st.events);
        drop(st);
        Ok(s)
    }

    /// The stored events (checked, cleaned, at most max_events, unexpired) and whether the file must be rewritten.
    fn load(&self, now: u64) -> (Vec<Live>, bool) {
        let path = self.cfg.dir.join(FILE_NAME);
        let mut buf = Vec::new();
        match fs::File::open(&path) {
            Err(_) => return (Vec::new(), false),
            Ok(f) => {
                if f.take(FILE_MAX + 1).read_to_end(&mut buf).is_err() {
                    buf.clear();
                    buf.extend_from_slice(b"\xff"); // unreadable: moved aside below
                }
            }
        }
        let img = if buf.len() as u64 > FILE_MAX { None } else { serde_json::from_slice::<Image>(&buf).ok() };
        let Some(img) = img.filter(|i| i.format == FORMAT) else {
            inc(&self.counters.bad_file);
            let aside = self.cfg.dir.join(format!("{}.bad-{}", FILE_NAME, now));
            let _ = fs::rename(&path, &aside);
            eprintln!("[events] {} is not a calendar file: moved to {} and started empty", FILE_NAME, aside.display());
            return (Vec::new(), true);
        };
        let mut out: Vec<Live> = Vec::new();
        let mut rewrite = false;
        for e in img.events {
            match checked(e, self.cfg.answers_max) {
                Some((e, changed)) if !out.iter().any(|l| l.e.id == e.id) => {
                    rewrite |= changed;
                    out.push(Live { e, source: None });
                }
                _ => {
                    inc(&self.counters.dropped_at_load);
                    rewrite = true;
                }
            }
        }
        sort(&mut out);
        let before = out.len();
        out.retain(|l| !expired(&l.e, now));
        self.counters.swept.fetch_add((before - out.len()) as u64, Ordering::Relaxed);
        rewrite |= before != out.len();
        if out.len() > self.cfg.max_events {
            // a smaller --events-max than the file: the soonest stay
            self.counters.dropped_at_load.fetch_add((out.len() - self.cfg.max_events) as u64, Ordering::Relaxed);
            out.truncate(self.cfg.max_events);
            rewrite = true;
        }
        (out, rewrite)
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

    /// The calendar file, then the listing.
    fn save(&self, events: &[Live]) -> io::Result<()> {
        let img = Image { format: FORMAT.into(), events: events.iter().map(|l| l.e.clone()).collect() };
        let bytes = serde_json::to_vec(&img).map_err(io::Error::other)?;
        if bytes.len() as u64 > FILE_MAX {
            return Err(io::Error::other("calendar above FILE_MAX"));
        }
        self.write_atomic(FILE_NAME, &bytes)?;
        self.write_listing(events)
    }

    /// `events.txt` for the owner's kit tool: one line per event, every text already cleaned (no control character).
    fn write_listing(&self, events: &[Live]) -> io::Result<()> {
        let mut t = String::from("# blt2 etkinlik takvimi (EVT-SRV): id  başlangıç (UTC)  geliyor/gelemiyor/belki  açan  başlık | oda\n");
        for l in events {
            let e = &l.e;
            let count = |w: EventAnswer| e.answers.iter().filter(|a| a.answer == w).count();
            let (yes, no, maybe) = (count(EventAnswer::Yes), count(EventAnswer::No), count(EventAnswer::Maybe));
            t.push_str(&format!("{}  {} UTC  {}/{}/{}  {}  {} | {}\n", e.id, utc_text(e.start_unix), yes, no, maybe, e.creator, e.title, e.room));
        }
        self.write_atomic(LIST_NAME, t.as_bytes())
    }

    /// Apply `f` to a copy of the events and write it; the copy replaces the events only when the file was written.
    fn commit<T>(&self, st: &mut State, f: impl FnOnce(&mut Vec<Live>) -> Result<T, EvtErr>) -> Result<T, EvtErr> {
        let mut next = st.events.clone();
        let out = f(&mut next)?;
        sort(&mut next);
        if let Err(e) = self.save(&next) {
            inc(&self.counters.write_errors);
            eprintln!("[events] write error: {}", e);
            return Err(EvtErr::Busy);
        }
        st.events = next;
        Ok(out)
    }

    fn note(&self, what: &str, id: &str, st: &State) {
        if self.cfg.log {
            let answers: usize = st.events.iter().map(|l| l.e.answers.len()).sum();
            eprintln!("[events] {} {} (events={} answers={})", what, id, st.events.len(), answers);
        }
    }

    fn refuse<T>(&self, e: EvtErr) -> Result<T, EvtErr> {
        inc(match e {
            EvtErr::Bad => &self.counters.refused_bad,
            EvtErr::Time => &self.counters.refused_time,
            EvtErr::NotFound => &self.counters.not_found,
            EvtErr::Denied => &self.counters.denied,
            EvtErr::Full => &self.counters.refused_full,
            EvtErr::AnswersFull => &self.counters.refused_answers_full,
            EvtErr::Limit => &self.counters.refused_limit,
            EvtErr::Busy => &self.counters.refused_busy,
        });
        Err(e)
    }

    /// The write budgets: the whole server always, the source unless it is exempt (`src` None).
    fn take_write(&self, st: &mut State, src: Option<IpAddr>, now_ms: u64) -> bool {
        let us = now_ms.saturating_mul(1000);
        if let Some(ip) = src {
            if !st.src_rate.allow(us, ip) {
                return false;
            }
        }
        crate::util::bucket_take(&mut st.global, us, self.cfg.global_burst, self.cfg.global_per_s)
    }

    fn drop_expired(&self, st: &mut State, now: u64) -> usize {
        let before = st.events.len();
        st.events.retain(|l| !expired(&l.e, now));
        before - st.events.len()
    }

    /// A page of the unexpired events, soonest first: (items, more, total). `key` (32 hex) marks the device's own answers.
    pub fn list(&self, page: u32, key: Option<&str>, now_ms: u64) -> Result<(Vec<EventView>, bool, u32), EvtErr> {
        self.list_for(page, key, false, now_ms)
    }

    /// [`list`](Self::list) for an app that knows "maybe" (`maybe`, EVT-BELKI) or not.
    pub fn list_for(&self, page: u32, key: Option<&str>, maybe: bool, now_ms: u64) -> Result<(Vec<EventView>, bool, u32), EvtErr> {
        if key.is_some_and(|k| !secret_ok(k)) {
            return self.refuse(EvtErr::Bad);
        }
        inc(&self.counters.lists);
        let now = now_ms / 1000;
        let st = self.st.lock().unwrap();
        let live: Vec<&Live> = st.events.iter().filter(|l| !expired(&l.e, now)).collect();
        let from = (page as usize).saturating_mul(PAGE_ITEMS);
        let items: Vec<EventView> = live.iter().skip(from).take(PAGE_ITEMS).map(|l| view(&l.e, key, maybe)).collect();
        let more = from.saturating_add(PAGE_ITEMS) < live.len();
        Ok((items, more, live.len() as u32))
    }

    /// A new event; returns it and its owner token (32 hex; only its hash is kept).
    pub fn create(&self, title: &str, start_unix: u64, room: &str, text: &str, name: &str, src: Option<IpAddr>, now_ms: u64) -> Result<(EventView, String), EvtErr> {
        let now = now_ms / 1000;
        let f = match fields(title, start_unix, room, text, name) {
            Ok(f) => f,
            Err(e) => return self.refuse(e),
        };
        if !in_window(f.start_unix, now) {
            return self.refuse(EvtErr::Time);
        }
        let mut st = self.st.lock().unwrap();
        if !self.take_write(&mut st, src, now_ms) {
            return self.refuse(EvtErr::Busy);
        }
        let swept = self.drop_expired(&mut st, now);
        self.counters.swept.fetch_add(swept as u64, Ordering::Relaxed);
        if st.events.len() >= self.cfg.max_events {
            return self.refuse(EvtErr::Full);
        }
        let today = now / 86_400;
        if let Some(ip) = src {
            if st.events.iter().filter(|l| l.source == Some(ip)).count() >= self.cfg.active_per_source {
                return self.refuse(EvtErr::Limit);
            }
            let n = match st.day.get(&ip) {
                Some(&(d, n)) if d == today => n,
                _ => 0,
            };
            if n >= self.cfg.creates_per_day {
                return self.refuse(EvtErr::Limit);
            }
            if !st.day.contains_key(&ip) && st.day.len() >= self.cfg.day_table_max {
                st.day.retain(|_, v| v.0 == today);
                if st.day.len() >= self.cfg.day_table_max {
                    return self.refuse(EvtErr::Limit);
                }
            }
        }
        let id = loop {
            let mut b = [0u8; 8];
            crate::util::os_random(&mut b);
            let id = crate::util::hex(&b);
            if !st.events.iter().any(|l| l.e.id == id) {
                break id;
            }
        };
        let mut t = [0u8; 16];
        crate::util::os_random(&mut t);
        let token = crate::util::hex(&t);
        let e = StoredEvent {
            owner: owner_hash(&id, &token),
            id,
            title: f.title,
            start_unix: f.start_unix,
            room: f.room,
            text: f.text,
            creator: f.name,
            created_unix: now,
            rev: 1,
            answers: Vec::new(),
        };
        let v = view(&e, None, true);
        let res = self.commit(&mut st, |evs| {
            evs.push(Live { e, source: src });
            Ok(())
        });
        if res.is_err() {
            return self.refuse(EvtErr::Busy);
        }
        if let Some(ip) = src {
            let d = st.day.entry(ip).or_insert((today, 0));
            if d.0 != today {
                *d = (today, 0);
            }
            d.1 += 1;
        }
        inc(&self.counters.created);
        self.note("created", &v.id, &st);
        Ok((v, token))
    }

    /// Find the event `id` (format checked by the caller) and check `token`.
    fn owned(st: &State, id: &str, token: &str) -> Result<usize, EvtErr> {
        let i = st.events.iter().position(|l| l.e.id == id).ok_or(EvtErr::NotFound)?;
        if !ct_eq(&st.events[i].e.owner, &owner_hash(id, token)) {
            return Err(EvtErr::Denied);
        }
        Ok(i)
    }

    #[allow(clippy::too_many_arguments)]
    pub fn edit(&self, id: &str, token: &str, title: &str, start_unix: u64, room: &str, text: &str, name: &str, src: Option<IpAddr>, now_ms: u64) -> Result<EventView, EvtErr> {
        self.edit_for(id, token, title, start_unix, room, text, name, false, src, now_ms)
    }

    /// [`edit`](Self::edit) for an app that knows "maybe" (`maybe`, EVT-BELKI) or not (the answers in the result).
    #[allow(clippy::too_many_arguments)]
    pub fn edit_for(&self, id: &str, token: &str, title: &str, start_unix: u64, room: &str, text: &str, name: &str, maybe: bool, src: Option<IpAddr>, now_ms: u64) -> Result<EventView, EvtErr> {
        let now = now_ms / 1000;
        if !id_ok(id) || !secret_ok(token) {
            return self.refuse(EvtErr::Bad);
        }
        let f = match fields(title, start_unix, room, text, name) {
            Ok(f) => f,
            Err(e) => return self.refuse(e),
        };
        let mut st = self.st.lock().unwrap();
        if !self.take_write(&mut st, src, now_ms) {
            return self.refuse(EvtErr::Busy);
        }
        let i = match Self::owned(&st, id, token) {
            Ok(i) => i,
            Err(e) => return self.refuse(e),
        };
        if f.start_unix != st.events[i].e.start_unix && !in_window(f.start_unix, now) {
            return self.refuse(EvtErr::Time);
        }
        let res = self.commit(&mut st, |evs| {
            let e = &mut evs[i].e;
            e.title = f.title;
            e.start_unix = f.start_unix;
            e.room = f.room;
            e.text = f.text;
            e.creator = f.name;
            e.rev = e.rev.saturating_add(1);
            Ok(view(e, None, maybe))
        });
        match res {
            Ok(v) => {
                inc(&self.counters.edited);
                self.note("edited", id, &st);
                Ok(v)
            }
            Err(e) => self.refuse(e),
        }
    }

    pub fn delete(&self, id: &str, token: &str, src: Option<IpAddr>, now_ms: u64) -> Result<(), EvtErr> {
        if !id_ok(id) || !secret_ok(token) {
            return self.refuse(EvtErr::Bad);
        }
        let mut st = self.st.lock().unwrap();
        if !self.take_write(&mut st, src, now_ms) {
            return self.refuse(EvtErr::Busy);
        }
        let i = match Self::owned(&st, id, token) {
            Ok(i) => i,
            Err(e) => return self.refuse(e),
        };
        match self.commit(&mut st, |evs| {
            evs.remove(i);
            Ok(())
        }) {
            Ok(()) => {
                inc(&self.counters.deleted);
                self.note("deleted", id, &st);
                Ok(())
            }
            Err(e) => self.refuse(e),
        }
    }

    /// A device's answer: yes / no (a new answer or a change of the device's earlier one), none (withdraw).
    #[allow(clippy::too_many_arguments)]
    pub fn answer(&self, id: &str, key: &str, name: &str, ans: EventAnswerReq, src: Option<IpAddr>, now_ms: u64) -> Result<EventView, EvtErr> {
        self.answer_for(id, key, name, ans, false, src, now_ms)
    }

    /// [`answer`](Self::answer) for an app that knows "maybe" (`maybe`, EVT-BELKI) or not. "maybe" from an app that does
    /// not say it knows the word is refused as EVENT_BAD before anything is touched (never stored as a yes or a no).
    #[allow(clippy::too_many_arguments)]
    pub fn answer_for(&self, id: &str, key: &str, name: &str, ans: EventAnswerReq, maybe: bool, src: Option<IpAddr>, now_ms: u64) -> Result<EventView, EvtErr> {
        let now = now_ms / 1000;
        let name = clean_name(name);
        if !id_ok(id) || !secret_ok(key) || name.is_empty() || (ans == EventAnswerReq::Maybe && !maybe) {
            return self.refuse(EvtErr::Bad);
        }
        let mut st = self.st.lock().unwrap();
        if !self.take_write(&mut st, src, now_ms) {
            return self.refuse(EvtErr::Busy);
        }
        let Some(i) = st.events.iter().position(|l| l.e.id == id && !expired(&l.e, now)) else {
            return self.refuse(EvtErr::NotFound);
        };
        let k = answer_key(id, key);
        let at = st.events[i].e.answers.iter().position(|a| ct_eq(&a.k, &k));
        let answer = match ans {
            EventAnswerReq::Yes => Some(EventAnswer::Yes),
            EventAnswerReq::No => Some(EventAnswer::No),
            EventAnswerReq::Maybe => Some(EventAnswer::Maybe),
            EventAnswerReq::None => None,
        };
        if at.is_none() && answer.is_none() {
            return Ok(view(&st.events[i].e, Some(key), maybe)); // nothing to withdraw: no write
        }
        if at.is_none() && st.events[i].e.answers.len() >= self.cfg.answers_max {
            return self.refuse(EvtErr::AnswersFull);
        }
        let res = self.commit(&mut st, |evs| {
            let e = &mut evs[i].e;
            match (at, answer) {
                (Some(j), Some(a)) => {
                    e.answers[j].answer = a;
                    e.answers[j].name = name;
                }
                (Some(j), None) => {
                    e.answers.remove(j);
                }
                (None, Some(a)) => e.answers.push(StoredAnswer { k, name, answer: a, t: now }),
                (None, None) => {}
            }
            e.rev = e.rev.saturating_add(1);
            Ok(view(e, Some(key), maybe))
        });
        match res {
            Ok(v) => {
                inc(if answer.is_some() { &self.counters.answered } else { &self.counters.withdrawn });
                self.note(if answer.is_some() { "answered" } else { "withdrawn" }, id, &st);
                Ok(v)
            }
            Err(e) => self.refuse(e),
        }
    }

    /// Remove the events that ended (start + 6 h); returns how many went.
    pub fn sweep(&self, now: u64) -> usize {
        let mut st = self.st.lock().unwrap();
        if !st.events.iter().any(|l| expired(&l.e, now)) {
            return 0;
        }
        let n = st.events.iter().filter(|l| expired(&l.e, now)).count();
        let res = self.commit(&mut st, |evs| {
            evs.retain(|l| !expired(&l.e, now));
            Ok(())
        });
        if res.is_err() {
            return 0;
        }
        self.counters.swept.fetch_add(n as u64, Ordering::Relaxed);
        n
    }

    /// Apply the owner's command files in `admin/` (`sil.<id>`, `hepsini-sil`; anything else is left alone); each
    /// applied file is removed. Returns the events deleted.
    pub fn poll_admin(&self) -> usize {
        let dir = self.cfg.dir.join(ADMIN_DIR);
        let Ok(rd) = fs::read_dir(&dir) else { return 0 };
        let mut cmds: Vec<String> = Vec::new();
        for e in rd.flatten().take(ADMIN_PER_POLL * 4) {
            let n = e.file_name().to_string_lossy().into_owned();
            let valid = n == ADMIN_DELETE_ALL || n.strip_prefix(ADMIN_DELETE_PREFIX).is_some_and(id_ok);
            if valid && cmds.len() < ADMIN_PER_POLL {
                cmds.push(n);
            }
        }
        if cmds.is_empty() {
            return 0;
        }
        cmds.sort();
        let mut st = self.st.lock().unwrap();
        let all = cmds.iter().any(|c| c == ADMIN_DELETE_ALL);
        let ids: Vec<&str> = cmds.iter().filter_map(|c| c.strip_prefix(ADMIN_DELETE_PREFIX)).collect();
        let gone = |l: &Live| all || ids.contains(&l.e.id.as_str());
        let n = st.events.iter().filter(|l| gone(l)).count();
        if n > 0 {
            let res = self.commit(&mut st, |evs| {
                evs.retain(|l| !gone(l));
                Ok(())
            });
            if res.is_err() {
                return 0; // the command files stay: the next poll tries again
            }
        }
        drop(st);
        for c in &cmds {
            let _ = fs::remove_file(dir.join(c));
        }
        self.counters.admin_deleted.fetch_add(n as u64, Ordering::Relaxed);
        n
    }

    /// (events, answers) held now.
    pub fn usage(&self) -> (usize, usize) {
        let st = self.st.lock().unwrap();
        (st.events.len(), st.events.iter().map(|l| l.e.answers.len()).sum())
    }

    pub fn counters_line(&self) -> String {
        let c = &self.counters;
        let g = |x: &AtomicU64| x.load(Ordering::Relaxed);
        let (n, a) = self.usage();
        format!(
            "events={} answers={} created={} edited={} deleted={} answered={} withdrawn={} swept={} admin_deleted={} lists={} \
             refused(bad={} time={} full={} answers_full={} limit={} busy={}) denied={} not_found={} write_errors={} \
             bad_file={} dropped_at_load={}",
            n,
            a,
            g(&c.created),
            g(&c.edited),
            g(&c.deleted),
            g(&c.answered),
            g(&c.withdrawn),
            g(&c.swept),
            g(&c.admin_deleted),
            g(&c.lists),
            g(&c.refused_bad),
            g(&c.refused_time),
            g(&c.refused_full),
            g(&c.refused_answers_full),
            g(&c.refused_limit),
            g(&c.refused_busy),
            g(&c.denied),
            g(&c.not_found),
            g(&c.write_errors),
            g(&c.bad_file),
            g(&c.dropped_at_load)
        )
    }
}

/// The `blt2-events` maintenance thread: owner commands every 2 s, the sweep every minute. `log`: one line per change
/// (counts only: no names, no texts, no addresses).
pub fn spawn_maintenance(store: Arc<EventStore>, log: bool) {
    let _ = std::thread::Builder::new().name("blt2-events".into()).spawn(move || {
        let mut last_sweep = std::time::Instant::now();
        loop {
            std::thread::sleep(Duration::from_secs(ADMIN_POLL_SECS));
            let n = store.poll_admin();
            if n > 0 && log {
                eprintln!("[events] owner deleted {} ({})", n, store.counters_line());
            }
            if last_sweep.elapsed() >= Duration::from_secs(SWEEP_SECS) {
                last_sweep = std::time::Instant::now();
                let n = store.sweep(unix_now_ms() / 1000);
                if n > 0 && log {
                    eprintln!("[events] swept {} ({})", n, store.counters_line());
                }
            }
        }
    });
}

// ------------------------------------------------------------------ blt2-server flags

/// `--events on|off` (default off), `--events-dir PATH` (required with on), `--events-max N` (64, 1..=256). On needs
/// `--mode dedicated` (LAN rooms have no calendar). Exits with a usage line on a bad combination.
pub fn flags(args: &crate::util::Args, dedicated: bool) -> Option<EventsConfig> {
    let on = match args.get("--events").as_deref() {
        None | Some("off") => false,
        Some("on") => true,
        Some(v) => {
            eprintln!("--events on|off, not {v}");
            std::process::exit(2);
        }
    };
    let dir = args.get("--events-dir");
    let max: usize = args.parse("--events-max", EVENTS_MAX_DEFAULT);
    if !on {
        return None;
    }
    if !dedicated {
        eprintln!("--events on needs --mode dedicated (EVT-SRV: the event calendar is a dedicated-server feature)");
        std::process::exit(2);
    }
    let Some(dir) = dir.filter(|d| !d.is_empty()) else {
        eprintln!("--events on needs --events-dir PATH");
        std::process::exit(2);
    };
    if max == 0 || max > EVENTS_MAX_BOUND {
        eprintln!("--events-max must be 1..={}", EVENTS_MAX_BOUND);
        std::process::exit(2);
    }
    let mut c = EventsConfig::new(PathBuf::from(dir));
    c.max_events = max;
    c.log = true;
    Some(c)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utc_text_known_values() {
        assert_eq!(utc_text(0), "1970-01-01 00:00");
        assert_eq!(utc_text(951_782_400), "2000-02-29 00:00");
        assert_eq!(utc_text(1_795_000_000), "2026-11-18 11:06");
        assert_eq!(utc_text(4_102_444_799), "2099-12-31 23:59");
    }

    #[test]
    fn cleaning_rules() {
        assert_eq!(clean_text("  Cuma\u{1b}[31m gecesi\n ", 40), "Cuma[31m gecesi");
        assert_eq!(clean_text("\u{202e}abc\u{200b}d", 40), "abcd");
        assert_eq!(clean_text("abcdef", 3), "abc");
        assert_eq!(clean_text("ab   cd   ", 4), "ab");
        assert_eq!(clean_name(" [[Sistem] x"), "Sistem] x");
        assert_eq!(clean_name("ŞÇĞüöı1234567"), "ŞÇĞüöı1234");
        assert!(secret_ok(&"a".repeat(32)) && !secret_ok(&"A".repeat(32)) && !secret_ok(&"a".repeat(31)));
        assert!(id_ok("0123456789abcdef") && !id_ok("0123456789abcdeg"));
    }
}
