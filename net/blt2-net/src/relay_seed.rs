//! 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`; design `docs/v36/E-DURUM-TASARIM.md` §6 row 2): the relay's part of the
//! round-start state transfer. A child module of the spectator core (`relay_spect`), so every hook there is one line.
//!
//! - **Roles** (the lobby's `RelayCmd::SeedRole`, kept with the spectator ticket): the match parent's *uploader*
//!   (`SeedHost`), a *newcomer that asked* (`SpectateRoom mode "take"` + `seed`; it waits for the host's answer,
//!   `RelayCmd::SeedAnswer`) and a *player returning to its own seat* (`RejoinRoom` + `seed`; never asked, ruling 287
//!   item 2). A session whose ticket has a role gets WELCOME [`SERVER_FLAG_SEED`]; nobody else ever sees SPEC_SEED.
//! - **The store** (per relay room): the newest base (the full container of the newest round start, R) and the newest J
//!   delta against it, as the uploader sent them (ruling 287 item 3: in server rooms the host sends at every round start).
//!   OPEN's size is checked against the cap of its kind, the room's and the relay's seed memory before a byte is
//!   buffered; the container's own header (B2DZ v1: kind, point, key, length, base, game SHA-1 = the room's ROM) as soon as
//!   it arrived; its SHA-256 at END. A refusal is a STATUS to the uploader: the room goes on.
//! - **A newcomer**: granted (host's yes, or its own seat) it gets the base at once (prefetch) and, at its J (the J stored
//!   now if within the cap, else the next one), the J delta; it then streams the sets from J on (SPEC_REQ resume, the
//!   spectator lane unchanged) and sends READY with the key it loaded. Not READY within [`SYNC_CAP_US`] of its J, or a
//!   round start first: MISSED, it tries the next J ([`SEED_MISSES_MAX`] times). READY then a round start: done.
//! - **Ends**: match end (`spect_ds_close`), host gone (host statue, parent lost: migration), room close: every transfer
//!   and wait of the room ends with a STATUS, the store goes. A newcomer that leaves (its ticket removed) is forgotten.
//!
//! - **G-SUNUCU-NOKTA (ruling 291): the replay point** (OPEN point P): the uploader's round start as a delta against the
//!   previous round start, sent only when its lobby answer said `points` (`--replays on --replay-points on`). Its base
//!   must be the newest point of the room's server-replay stream (`relay_b5`); it is checked like any upload (caps,
//!   header, game, SHA-256), handed to that stream at END and never stored here nor sent to anybody (STATUS STORED, or
//!   NO_BASE when the stream took no point for its base). 3.7 R-TEKRAR (H-376): only the replay point of the round start
//!   that waits for it (its R stored first, same key) is taken; any other P is NO_BASE, so P never adds a point an R did
//!   not bring.
//!
//! With `RelayConfig::seed` off no role is ever set: nothing here runs and SPEC_SEED stays the protocol error it was.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::Arc;

use sha2::{Digest, Sha256};

use super::{refund, take_bytes};
use crate::proto::wire::mode;
use crate::relay::{Relay, RelayEvent};
use crate::seed_wire::*;
use crate::spect_wire::SERVER_FLAG_SEED;

pub use crate::seed_wire::seed_role as role;

/// The relay's seed counters (tests, the report).
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize)]
pub struct SeedCounters {
    pub opens: u64,
    pub stored_r: u64,
    pub stored_j: u64,
    /// G-SUNUCU-NOKTA: replay points the server replay's stream took
    pub stored_p: u64,
    pub refused: BTreeMap<u8, u64>,
    pub bytes_in: u64,
    pub bytes_out: u64,
    pub records_out: u64,
    pub granted: u64,
    pub answered_no: u64,
    pub ready: u64,
    pub done: u64,
    pub missed: u64,
    pub failed: u64,
    pub cancelled: u64,
    pub evicted: u64,
}

struct Stored {
    open: SeedOpen,
    data: Arc<Vec<u8>>,
}

struct Upload {
    sid: u64,
    open: SeedOpen,
    buf: Vec<u8>,
    last_us: u64,
    head_ok: bool,
    game_ok: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum JState {
    /// waits for the host's answer
    Asked,
    /// granted, waits for a J (the base is prefetched)
    Waiting,
    /// its J's containers are queued / sent; READY expected by `deadline`
    Target { key: (u32, u32), sent: bool },
    /// READY for its J; done at the next round start
    Ready { key: (u32, u32) },
    Done,
    Refused,
    Failed,
    Cancelled,
}

struct Joiner {
    st: JState,
    misses: u32,
    deadline: u64,
    /// what its current session holds or has queued (reset with every new session)
    sent_base: Option<(u32, u32)>,
    sent_delta: Option<(u32, u32)>,
    /// 3.6 SEED-KUYRUK (H-304): a READY_BAD was sent since its state last moved to Waiting / Target (or since its
    /// session began); another stray READY before that is a protocol error
    bad_ready: bool,
    /// 3.7 N-HOSTDONUS: the STATUS its transfer ended with (0 = it runs); a session that binds later hears it again
    end: u8,
}

#[derive(Default)]
struct SeedRoom {
    uploader: Option<u8>,
    upload: Option<Upload>,
    base: Option<Stored>,
    delta: Option<Stored>,
    /// when the newest J was stored
    j_at: u64,
    /// bytes held: stored + the upload's reservation
    bytes: usize,
    joiners: BTreeMap<u8, Joiner>,
    last_use: u64,
    /// 3.7 N-CILA (KI-2): since when no uploader session is live (None = one is)
    up_gone_at: Option<u64>,
}

impl SeedRoom {
    fn stored_bytes(&self) -> usize {
        self.base.as_ref().map_or(0, |s| s.data.len()) + self.delta.as_ref().map_or(0, |s| s.data.len())
    }
}

/// One queued item of a session.
enum Out {
    /// an encoded record body (STATUS)
    Rec(Vec<u8>),
    /// a container: OPEN, DATA from `off`, END
    Box { open: SeedOpen, data: Arc<Vec<u8>>, off: usize, opened: bool, base: bool },
}

struct SeedSess {
    room: u32,
    spect: u8,
    role: u8,
    q: VecDeque<Out>,
    bucket: (f64, u64),
    xfer: u32,
    /// 3.6 SEED-KUYRUK (H-304): a record found the queue full ([`SEED_QUEUE_MAX`]); BYE QUEUE_CAP at its next flush
    over: bool,
}

/// The relay's seed state (`RelaySpect::seed`).
#[derive(Default)]
pub struct SeedState {
    rooms: HashMap<u32, SeedRoom>,
    sess: HashMap<u64, SeedSess>,
    bytes: usize,
    bucket: (f64, u64),
    pub counters: SeedCounters,
    /// tests: smaller memory caps (0 = the constants)
    pub room_max: usize,
    pub relay_max: usize,
}

impl SeedState {
    fn room_max(&self) -> usize {
        if self.room_max == 0 { SEED_ROOM_MAX } else { self.room_max }
    }
    fn relay_max(&self) -> usize {
        if self.relay_max == 0 { SEED_RELAY_MAX } else { self.relay_max }
    }
}

fn status(code: u8, xfer: u32, key: (u32, u32)) -> Vec<u8> {
    SeedRec::Status { code, xfer, ds_epoch: key.0, n: key.1 }.encode_body()
}

const ST_GRANTED: &str = "seed_granted";
const ST_SENT: &str = "seed_sent";
const ST_READY: &str = "seed_ready";
const ST_DONE: &str = "seed_done";
const ST_MISSED: &str = "seed_missed";
const ST_FAILED: &str = "seed_failed";
const ST_REFUSED: &str = "seed_refused";
const ST_CANCEL: &str = "seed_cancel";

impl Relay {
    // ------------------------------------------------------------ public API

    pub fn seed_counters(&self) -> &SeedCounters {
        &self.spect.seed.counters
    }

    /// Tests: smaller seed memory caps (bytes per room, per relay).
    pub fn seed_caps(&mut self, room: usize, relay: usize) {
        self.spect.seed.room_max = room;
        self.spect.seed.relay_max = relay;
    }

    /// The DataSharing epoch a container of `room` must name now (tests, tools).
    pub fn seed_ds_epoch(&self, room: u32) -> Option<u32> {
        self.rooms.get(&room).and_then(|r| r.ds.as_ref()).map(|d| d.epoch)
    }

    /// Bytes the seed store holds (all rooms, or one).
    pub fn seed_bytes(&self, room: Option<u32>) -> usize {
        match room {
            None => self.spect.seed.bytes,
            Some(r) => self.spect.seed.rooms.get(&r).map_or(0, |x| x.bytes),
        }
    }

    /// The keys of the room's stored base and J delta.
    pub fn seed_stored(&self, room: u32) -> (Option<(u32, u32)>, Option<(u32, u32)>) {
        let r = self.spect.seed.rooms.get(&room);
        (r.and_then(|r| r.base.as_ref()).map(|s| s.open.key()), r.and_then(|r| r.delta.as_ref()).map(|s| s.open.key()))
    }

    /// The state of newcomer `spect` (tests, logs): "asked", "waiting", "target", "sent", "ready", "done", "refused",
    /// "failed", "cancelled".
    pub fn seed_joiner(&self, room: u32, spect: u8) -> Option<&'static str> {
        let j = self.spect.seed.rooms.get(&room)?.joiners.get(&spect)?;
        Some(match j.st {
            JState::Asked => "asked",
            JState::Waiting => "waiting",
            JState::Target { sent: false, .. } => "target",
            JState::Target { sent: true, .. } => "sent",
            JState::Ready { .. } => "ready",
            JState::Done => "done",
            JState::Refused => "refused",
            JState::Failed => "failed",
            JState::Cancelled => "cancelled",
        })
    }

    /// `RelayCmd::SeedRole`: the seed role of the ticket of spectator `spect` of `room` (after its AddSpectator /
    /// AddRejoiner). Only with `--seed on`. Returns whether it applied.
    pub fn seed_role(&mut self, now: u64, room: u32, spect: u8, r: u8) -> bool {
        if !self.cfg.seed || r == role::NONE || r > role::WATCH {
            return false;
        }
        let Some(id) = self.spect.rooms.get(&room).and_then(|x| x.slots.get(spect as usize).copied().flatten()) else {
            return false;
        };
        let Some(t) = self.spect.tickets.get_mut(&id) else { return false };
        // a newcomer's / returning player's role only on its own kind of ticket; the uploader and a watcher (DURUM-YOLLAR) on
        // a plain one
        if (r == role::HOST || r == role::WATCH) != t.rejoin.is_none() {
            return false;
        }
        t.seed = r;
        // 3.7 N-HOSTDONUS (H-430): the room's host is a statue: no state will come any more in this match (`SeedHost` is refused
        // for the statue's seat, also after its player returned), so nobody may wait for one
        let host_gone = self.rooms.get(&room).map_or(false, |x| x.hs.is_some());
        let sr = self.spect.seed.rooms.entry(room).or_default();
        sr.last_use = now;
        match r {
            role::HOST => sr.uploader = Some(spect),
            _ => {
                sr.joiners.insert(spect, Joiner { st: JState::Asked, misses: 0, deadline: 0, sent_base: None, sent_delta: None, bad_ready: false, end: 0 });
                if host_gone {
                    self.spect.seed.counters.cancelled += 1;
                    self.seed_joiner_end(room, spect, JState::Cancelled, status::HOST_GONE, ST_CANCEL);
                } else if r == role::OWN || r == role::WATCH {
                    self.seed_grant(now, room, spect);
                }
            }
        }
        true
    }

    /// `RelayCmd::SeedAnswer`: the host's answer for newcomer `spect` (only while it waits for one).
    pub fn seed_answer(&mut self, now: u64, room: u32, spect: u8, accept: bool) -> bool {
        let asked = self.spect.seed.rooms.get(&room).and_then(|r| r.joiners.get(&spect)).map_or(false, |j| j.st == JState::Asked);
        if !asked {
            return false;
        }
        if accept {
            self.seed_grant(now, room, spect);
        } else {
            self.spect.seed.counters.answered_no += 1;
            self.seed_joiner_end(room, spect, JState::Refused, status::REFUSED, ST_REFUSED);
        }
        true
    }

    // ------------------------------------------------------------ hooks (one line each in relay_spect)

    /// The WELCOME flags a ticket's session gets on top of SPECTATE.
    pub(super) fn seed_welcome_flags(&self, tid: &[u8; 16]) -> u32 {
        match self.spect.tickets.get(tid) {
            Some(t) if t.seed != role::NONE => SERVER_FLAG_SEED,
            _ => 0,
        }
    }

    /// A session bound on a ticket with a seed role.
    pub(super) fn seed_session(&mut self, now: u64, sid: u64, tid: &[u8; 16]) {
        let Some((room, spect, r)) = self.spect.tickets.get(tid).filter(|t| t.seed != role::NONE).map(|t| (t.room, t.spect, t.seed)) else {
            return;
        };
        self.spect.seed.sess.insert(sid, SeedSess { room, spect, role: r, q: VecDeque::new(), bucket: (0.0, 0), xfer: 0, over: false });
        if let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|x| x.joiners.get_mut(&spect)) {
            j.sent_base = None;
            j.sent_delta = None;
            j.bad_ready = false;
            if let JState::Target { key, .. } = j.st {
                j.st = JState::Target { key, sent: false };
            }
        }
        let _ = now;
        if r != role::HOST {
            // 3.7 N-HOSTDONUS: a transfer that ended before this session was bound (its STATUS had no session to go to, and the
            // newcomer would hold its game for a state that never comes)
            let end = self.spect.seed.rooms.get(&room).and_then(|x| x.joiners.get(&spect)).map_or(0, |j| j.end);
            if end != 0 {
                self.seed_push(sid, status(end, 0, (0, 0)));
            }
            // a granted newcomer that reconnects hears it again
            let granted = self
                .spect
                .seed
                .rooms
                .get(&room)
                .and_then(|x| x.joiners.get(&spect))
                .map_or(false, |j| !matches!(j.st, JState::Asked | JState::Refused | JState::Failed | JState::Cancelled));
            if granted {
                self.seed_push(sid, status(status::GRANTED, 0, (0, 0)));
            }
        }
    }

    /// A SPEC_SEED record may come from this session (its role says who may send what); false = protocol error.
    pub(super) fn seed_allowed(&self, sid: u64, r: &SeedRec) -> bool {
        match self.spect.seed.sess.get(&sid) {
            Some(s) if s.role == role::HOST => r.from_uploader(),
            Some(_) => r.from_newcomer(),
            None => false,
        }
    }

    /// 3.6 SEED-KUYRUK (H-304): the bytes of the session's queued STATUS records (`spect_flush_one` adds them to the
    /// spectator lane's QueueCap sum; a container counts nothing here: its bytes are the room store's) and whether a
    /// record found its queue full (then the session is dropped with BYE QUEUE_CAP).
    pub(super) fn seed_queued(&self, sid: u64) -> (usize, bool) {
        match self.spect.seed.sess.get(&sid) {
            Some(s) => (s.q.iter().map(|o| if let Out::Rec(b) = o { b.len() } else { 0 }).sum(), s.over),
            None => (0, false),
        }
    }

    /// The session ended (spect_drop): its queue goes; an upload of it is dropped.
    pub(super) fn seed_session_gone(&mut self, sid: u64) {
        let Some(s) = self.spect.seed.sess.remove(&sid) else { return };
        if s.role == role::HOST {
            self.seed_drop_upload(s.room, None);
        }
    }

    /// RemoveSpectator / a replaced ticket: the newcomer (or the uploader) of index `spect` is forgotten.
    pub(super) fn seed_forget(&mut self, room: u32, spect: u8) {
        let Some(r) = self.spect.seed.rooms.get_mut(&room) else { return };
        r.joiners.remove(&spect);
        if r.uploader == Some(spect) {
            r.uploader = None;
            self.seed_drop_upload(room, None);
        }
    }

    /// The match ended (`spect_ds_close`) / the parent is gone (host statue, parent lost) / the room closes: every
    /// transfer and wait ends with `code`, the store goes.
    pub(super) fn seed_room_end(&mut self, room: u32, code: u8) {
        let Some(r) = self.spect.seed.rooms.get(&room) else { return };
        let joiners: Vec<u8> = r
            .joiners
            .iter()
            .filter(|(_, j)| !matches!(j.st, JState::Refused | JState::Failed | JState::Cancelled | JState::Done))
            .map(|(k, _)| *k)
            .collect();
        for spect in joiners {
            self.spect.seed.counters.cancelled += 1;
            self.seed_joiner_end(room, spect, JState::Cancelled, code, ST_CANCEL);
        }
        self.seed_drop_upload(room, Some(code));
        let Some(r) = self.spect.seed.rooms.get_mut(&room) else { return };
        let freed = r.bytes;
        r.base = None;
        r.delta = None;
        r.bytes = 0;
        self.spect.seed.bytes -= freed;
    }

    /// The room closed: its seed state goes entirely (the sessions keep their last STATUS until their BYE).
    pub(super) fn seed_close_room(&mut self, room: u32) {
        self.seed_room_end(room, status::MATCH_END);
        self.spect.seed.rooms.remove(&room);
    }

    // ------------------------------------------------------------ the uploader

    /// A SPEC_SEED record in R order from session `sid` (allowed by its role). False = a protocol error (the caller
    /// drops the session): 3.6 SEED-KUYRUK, a second stray READY (`seed_ready`).
    pub(super) fn seed_rx(&mut self, now: u64, sid: u64, rec: SeedRec) -> bool {
        let Some((room, r)) = self.spect.seed.sess.get(&sid).map(|s| (s.room, s.role)) else { return true };
        match rec {
            SeedRec::Open(o) if r == role::HOST => self.seed_open(now, sid, room, o),
            SeedRec::Data { xfer, offset, data } if r == role::HOST => self.seed_data(now, sid, room, xfer, offset, &data),
            SeedRec::End { xfer, size } if r == role::HOST => self.seed_end(now, sid, room, xfer, size),
            SeedRec::Ready { ds_epoch, n } if r != role::HOST => return self.seed_ready(now, sid, room, (ds_epoch, n)),
            _ => {}
        }
        true
    }

    fn seed_refuse(&mut self, sid: u64, code: u8, xfer: u32, key: (u32, u32)) {
        *self.spect.seed.counters.refused.entry(code).or_insert(0) += 1;
        let room = self.spect.seed.sess.get(&sid).map_or(0, |s| s.room);
        self.log(|| format!("seed room {} upload {} refused: status {}", room, xfer, code));
        self.seed_push(sid, status(code, xfer, key));
    }

    fn seed_open(&mut self, now: u64, sid: u64, room: u32, o: SeedOpen) {
        self.spect.seed.counters.opens += 1;
        // a new OPEN replaces the transfer in flight
        self.seed_drop_upload(room, None);
        let key = o.key();
        let epoch = self.rooms.get(&room).and_then(|r| r.ds.as_ref()).map(|d| d.epoch);
        if epoch != Some(o.ds_epoch) {
            return self.seed_refuse(sid, status::NO_SESSION, o.xfer, key);
        }
        if o.size as usize > o.cap() {
            return self.seed_refuse(sid, status::TOO_LARGE, o.xfer, key);
        }
        if self.spect.rooms.get(&room).map(|r| r.watch8) != Some(o.watch8) {
            return self.seed_refuse(sid, status::IDENTITY, o.xfer, key);
        }
        if o.point == point::P {
            // G-SUNUCU-NOKTA: a replay point only while the server records them, against the stream's newest point
            if !self.replay_points_on() {
                return self.seed_refuse(sid, status::NO_SESSION, o.xfer, key);
            }
            if self.b5_point_last(room).map(|(e, n, _)| (e, n)) != Some(o.base_key()) {
                return self.seed_refuse(sid, status::NO_BASE, o.xfer, key);
            }
            // 3.7 R-TEKRAR (H-376): and only for the round start that waits for it (its R came first): NO_BASE otherwise,
            // the status a 3.6 app already counts as a refused replay point
            if self.b5_point_waiting(room) != Some(key) {
                return self.seed_refuse(sid, status::NO_BASE, o.xfer, key);
            }
        } else if o.box_kind == box_kind::DELTA {
            let base = self.spect.seed.rooms.get(&room).and_then(|r| r.base.as_ref()).map(|b| b.open.key());
            if base != Some(o.base_key()) {
                return self.seed_refuse(sid, status::NO_BASE, o.xfer, key);
            }
        }
        // memory: the room's cap counts what it holds plus this reservation; the relay's evicts idle rooms first
        let size = o.size as usize;
        let (room_max, relay_max) = (self.spect.seed.room_max(), self.spect.seed.relay_max());
        let held = self.spect.seed.rooms.get(&room).map_or(0, |r| r.bytes);
        if held + size > room_max {
            return self.seed_refuse(sid, status::FULL, o.xfer, key);
        }
        while self.spect.seed.bytes + size > relay_max {
            if !self.seed_evict(room) {
                return self.seed_refuse(sid, status::FULL, o.xfer, key);
            }
        }
        let sr = self.spect.seed.rooms.entry(room).or_default();
        sr.bytes += size;
        sr.last_use = now;
        sr.upload = Some(Upload { sid, open: o, buf: Vec::with_capacity(size), last_us: now, head_ok: false, game_ok: false });
        self.spect.seed.bytes += size;
    }

    /// Evict the store of the least recently used other room that has no newcomer in progress.
    fn seed_evict(&mut self, keep: u32) -> bool {
        let victim = self
            .spect
            .seed
            .rooms
            .iter()
            .filter(|(id, r)| {
                **id != keep
                    && r.stored_bytes() > 0
                    && r.upload.is_none()
                    && !r.joiners.values().any(|j| matches!(j.st, JState::Waiting | JState::Target { .. } | JState::Ready { .. }))
            })
            .min_by_key(|(id, r)| (r.last_use, **id))
            .map(|(id, _)| *id);
        let Some(v) = victim else { return false };
        let r = self.spect.seed.rooms.get_mut(&v).unwrap();
        let freed = r.stored_bytes();
        r.base = None;
        r.delta = None;
        r.bytes -= freed;
        self.spect.seed.bytes -= freed;
        self.spect.seed.counters.evicted += 1;
        true
    }

    /// Drop the room's upload in flight (its reservation is freed); `code` = tell the uploader.
    fn seed_drop_upload(&mut self, room: u32, code: Option<u8>) {
        let Some(r) = self.spect.seed.rooms.get_mut(&room) else { return };
        let Some(u) = r.upload.take() else { return };
        let res = u.open.size as usize;
        r.bytes -= res;
        self.spect.seed.bytes -= res;
        if let Some(c) = code {
            self.seed_refuse(u.sid, c, u.open.xfer, u.open.key());
        }
    }

    fn seed_data(&mut self, now: u64, sid: u64, room: u32, xfer: u32, offset: u32, data: &[u8]) {
        let rom = self.rooms.get(&room).and_then(|r| r.build).map(|(_, rom)| hex(&rom));
        // the stored base's state SHA-256 (container offset 24..56): a delta must name it as its base (offset 64..96);
        // G-SUNUCU-NOKTA: a replay point the state of the server replay stream's newest point
        let replay_point = self.spect.seed.rooms.get(&room).and_then(|r| r.upload.as_ref()).is_some_and(|u| u.open.point == point::P);
        let base_sha: Option<Vec<u8>> = if replay_point {
            self.b5_point_last(room).map(|(_, _, s)| s.to_vec())
        } else {
            self.spect.seed.rooms.get(&room).and_then(|r| r.base.as_ref()).and_then(|b| b.data.get(BOX_STATE_SHA).map(|s| s.to_vec()))
        };
        let Some(u) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.upload.as_mut()) else { return };
        if u.sid != sid || u.open.xfer != xfer {
            return; // DATA of a transfer that is gone: ignored
        }
        let (x, key) = (u.open.xfer, u.open.key());
        if offset as usize != u.buf.len() {
            self.seed_drop_upload(room, None);
            return self.seed_refuse(sid, status::BAD_DATA, x, key);
        }
        if u.buf.len() + data.len() > u.open.size as usize {
            self.seed_drop_upload(room, None);
            return self.seed_refuse(sid, status::TOO_LARGE, x, key);
        }
        u.buf.extend_from_slice(data);
        u.last_us = now;
        self.spect.seed.counters.bytes_in += data.len() as u64;
        let mut bad = None;
        if !u.head_ok && u.buf.len() >= SEED_BOX_HEAD {
            match box_head(&u.buf) {
                Some(h) => match box_check(&h, &u.open) {
                    // a delta against another capture of the same base key (the host's base changed): NO_BASE
                    None if h.kind == box_kind::DELTA && u.buf.get(BOX_BASE_SHA).map(|s| s.to_vec()) != base_sha => {
                        bad = Some(status::NO_BASE)
                    }
                    None => u.head_ok = true,
                    Some(c) => bad = Some(c),
                },
                None => bad = Some(status::HEADER),
            }
        }
        if bad.is_none() && u.head_ok && !u.game_ok {
            if let Some(h) = box_head(&u.buf) {
                if let Some(g) = box_game_sha1(&u.buf, &h) {
                    if Some(g) == rom {
                        u.game_ok = true;
                    } else {
                        bad = Some(status::IDENTITY);
                    }
                }
            }
        }
        if let Some(c) = bad {
            self.seed_drop_upload(room, None);
            self.seed_refuse(sid, c, x, key);
        }
    }

    fn seed_end(&mut self, now: u64, sid: u64, room: u32, xfer: u32, size: u32) {
        let Some(sr) = self.spect.seed.rooms.get_mut(&room) else { return };
        let Some(u) = sr.upload.as_ref() else { return };
        if u.sid != sid || u.open.xfer != xfer {
            return;
        }
        let u = sr.upload.take().unwrap();
        let res = u.open.size as usize;
        let ok = size == u.open.size
            && u.buf.len() == res
            && u.head_ok
            && u.game_ok
            && Sha256::digest(&u.buf).as_slice() == u.open.sha256;
        if !ok {
            sr.bytes -= res;
            self.spect.seed.bytes -= res;
            let code = if u.buf.len() == res && u.head_ok && !u.game_ok { status::IDENTITY } else { status::BAD_SHA };
            return self.seed_refuse(sid, code, u.open.xfer, u.open.key());
        }
        // G-SUNUCU-NOKTA: a replay point goes to the server replay's stream, never into the store (its reservation is freed)
        let key = u.open.key();
        let pt = u.open.point;
        if pt == point::P {
            sr.bytes -= res;
            self.spect.seed.bytes -= res;
            let data = Arc::new(u.buf);
            let took = self.b5_replay_point(room, key.0, key.1, &data);
            if took {
                self.spect.seed.counters.stored_p += 1;
            } else {
                *self.spect.seed.counters.refused.entry(status::NO_BASE).or_insert(0) += 1;
            }
            self.seed_push(sid, status(if took { status::STORED } else { status::NO_BASE }, xfer, key));
            self.log(|| format!("seed room {} replay point {}/{} ({} bytes): {}", room, key.0, key.1, res, if took { "kept" } else { "no base" }));
            return;
        }
        // store: an R replaces the base and the delta, a J the delta (the reservation becomes the stored bytes)
        let st = Stored { open: u.open, data: Arc::new(u.buf) };
        if pt == point::R {
            let data = st.data.clone();
            self.b5_point(room, key.0, key.1, &data); // DURUM-TEKRAR: a round point of the recording (off by default)
        }
        let Some(sr) = self.spect.seed.rooms.get_mut(&room) else { return };
        let freed = if pt == point::R {
            let f = sr.stored_bytes();
            sr.base = Some(st);
            sr.delta = None;
            for j in sr.joiners.values_mut() {
                j.sent_base = None; // a new base (also another capture under the same key) goes out again
            }
            f
        } else {
            let f = sr.delta.as_ref().map_or(0, |d| d.data.len());
            sr.delta = Some(st);
            sr.j_at = now;
            f
        };
        sr.bytes -= freed;
        sr.last_use = now;
        self.spect.seed.bytes -= freed;
        if pt == point::R {
            self.spect.seed.counters.stored_r += 1;
        } else {
            self.spect.seed.counters.stored_j += 1;
        }
        self.seed_push(sid, status(status::STORED, xfer, key));
        self.log(|| format!("seed room {} stored {} {}/{} ({} bytes)", room, if pt == point::R { "R" } else { "J" }, key.0, key.1, res));
        if pt == point::R {
            self.seed_round_start(now, room);
        } else {
            self.seed_new_j(now, room);
        }
    }

    // ------------------------------------------------------------ newcomers

    fn seed_grant(&mut self, now: u64, room: u32, spect: u8) {
        self.spect.seed.counters.granted += 1;
        let (j_at, delta) = match self.spect.seed.rooms.get(&room) {
            Some(r) => (r.j_at, r.delta.as_ref().map(|d| d.open.key())),
            None => return,
        };
        let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&spect)) else { return };
        j.st = JState::Waiting;
        j.bad_ready = false;
        // the J stored now, while its cap runs: this one; else the next J
        if let Some(k) = delta.filter(|_| now < j_at + SYNC_CAP_US) {
            j.st = JState::Target { key: k, sent: false };
            j.deadline = j_at + SYNC_CAP_US;
        }
        if let Some(sid) = self.seed_sid(room, spect) {
            self.seed_push(sid, status(status::GRANTED, 0, delta.unwrap_or((0, 0))));
        }
        self.events.push(RelayEvent::SpectState { room, spect, state: ST_GRANTED });
    }

    /// A J was stored: every waiting newcomer targets it.
    fn seed_new_j(&mut self, now: u64, room: u32) {
        let Some(r) = self.spect.seed.rooms.get_mut(&room) else { return };
        let Some(k) = r.delta.as_ref().map(|d| d.open.key()) else { return };
        for j in r.joiners.values_mut() {
            if j.st == JState::Waiting {
                j.st = JState::Target { key: k, sent: false };
                j.deadline = now + SYNC_CAP_US;
                j.bad_ready = false;
            }
        }
    }

    /// A round start was stored: READY newcomers are done; the ones still on their J missed it.
    fn seed_round_start(&mut self, _now: u64, room: u32) {
        let Some(r) = self.spect.seed.rooms.get(&room) else { return };
        let list: Vec<(u8, JState)> = r.joiners.iter().map(|(k, j)| (*k, j.st)).collect();
        for (spect, st) in list {
            match st {
                JState::Ready { .. } => {
                    self.spect.seed.counters.done += 1;
                    if let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&spect)) {
                        j.st = JState::Done;
                    }
                    self.events.push(RelayEvent::SpectState { room, spect, state: ST_DONE });
                }
                JState::Target { .. } => self.seed_miss(room, spect),
                _ => {}
            }
        }
    }

    fn seed_miss(&mut self, room: u32, spect: u8) {
        self.spect.seed.counters.missed += 1;
        let sid = self.seed_sid(room, spect);
        let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&spect)) else { return };
        let key = match j.st {
            JState::Target { key, .. } => key,
            _ => (0, 0),
        };
        j.misses += 1;
        if j.misses >= SEED_MISSES_MAX {
            self.spect.seed.counters.failed += 1;
            return self.seed_joiner_end(room, spect, JState::Failed, status::FAILED, ST_FAILED);
        }
        j.st = JState::Waiting;
        j.sent_delta = None;
        j.bad_ready = false;
        if let Some(sid) = sid {
            if let Some(s) = self.spect.seed.sess.get_mut(&sid) {
                s.q.retain(|o| matches!(o, Out::Box { base: true, .. }));
            }
            self.seed_push(sid, status(status::MISSED, 0, key));
        }
        self.events.push(RelayEvent::SpectState { room, spect, state: ST_MISSED });
    }

    fn seed_joiner_end(&mut self, room: u32, spect: u8, to: JState, code: u8, ev: &'static str) {
        let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&spect)) else { return };
        j.st = to;
        j.end = code;
        if let Some(sid) = self.seed_sid(room, spect) {
            if let Some(s) = self.spect.seed.sess.get_mut(&sid) {
                s.q.clear();
            }
            self.seed_push(sid, status(code, 0, (0, 0)));
        }
        self.events.push(RelayEvent::SpectState { room, spect, state: ev });
    }

    /// 3.6 SEED-KUYRUK (H-304): a READY that is not for the joiner's current J gets READY_BAD once; another one before
    /// its state moves on (a new J, a miss, a grant, a new session) answers nothing and returns false: a protocol error.
    /// An honest newcomer sends one READY per J it loaded (DURUM-ROLE.md §2), so it never sends a second stray one; a
    /// flood of them can no longer queue one STATUS each.
    fn seed_ready(&mut self, _now: u64, sid: u64, room: u32, key: (u32, u32)) -> bool {
        let Some(spect) = self.spect.seed.sess.get(&sid).map(|s| s.spect) else { return true };
        let Some(j) = self.spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&spect)) else { return true };
        match j.st {
            JState::Target { key: k, .. } if k == key => {
                j.st = JState::Ready { key };
                self.spect.seed.counters.ready += 1;
                self.seed_push(sid, status(status::READY_OK, 0, key));
                self.events.push(RelayEvent::SpectState { room, spect, state: ST_READY });
            }
            _ if j.bad_ready => return false,
            _ => {
                j.bad_ready = true;
                self.seed_push(sid, status(status::READY_BAD, 0, key));
            }
        }
        true
    }

    /// The live session of spectator `spect` of `room`.
    fn seed_sid(&self, room: u32, spect: u8) -> Option<u64> {
        let id = self.spect.rooms.get(&room)?.slots.get(spect as usize).copied().flatten()?;
        let sid = self.spect.tickets.get(&id)?.live?;
        self.spect.seed.sess.contains_key(&sid).then_some(sid)
    }

    /// Queue a STATUS record for session `sid`. 3.6 SEED-KUYRUK (H-304): never past [`SEED_QUEUE_MAX`] items; a record
    /// that finds the queue full is not queued and marks the session, which `spect_flush_one` then drops (QUEUE_CAP).
    fn seed_push(&mut self, sid: u64, body: Vec<u8>) {
        if let Some(s) = self.spect.seed.sess.get_mut(&sid) {
            if s.q.len() >= SEED_QUEUE_MAX {
                s.over = true;
                return;
            }
            s.q.push_back(Out::Rec(body));
        }
    }

    // ------------------------------------------------------------ timers and the down-link

    /// `spect_poll`: a stalled upload; newcomers past their cap; what each newcomer's session needs queued.
    pub(super) fn seed_poll(&mut self, now: u64) {
        if !self.cfg.seed {
            return;
        }
        let mut rooms: Vec<u32> = self.spect.seed.rooms.keys().copied().collect();
        rooms.sort_unstable();
        for room in rooms {
            let stalled = self.spect.seed.rooms.get(&room).and_then(|r| r.upload.as_ref()).map_or(false, |u| now > u.last_us + SEED_UPLOAD_IDLE_US);
            if stalled {
                self.seed_drop_upload(room, Some(status::TIMEOUT));
            }
            let late: Vec<u8> = self.spect.seed.rooms[&room]
                .joiners
                .iter()
                .filter(|(_, j)| matches!(j.st, JState::Target { .. }) && now > j.deadline)
                .map(|(k, _)| *k)
                .collect();
            for spect in late {
                self.seed_miss(room, spect);
            }
            self.seed_up_gone(now, room);
            // queue the containers a newcomer's session lacks (the base as soon as granted, its J's delta)
            let spects: Vec<u8> = self.spect.seed.rooms[&room].joiners.keys().copied().collect();
            for spect in spects {
                let Some(sid) = self.seed_sid(room, spect) else { continue };
                let r = &self.spect.seed.rooms[&room];
                let j = &r.joiners[&spect];
                let mut add: Vec<(SeedOpen, Arc<Vec<u8>>, bool)> = Vec::new();
                let mut sent_base = j.sent_base;
                let mut sent_delta = j.sent_delta;
                let want = matches!(j.st, JState::Waiting | JState::Target { .. });
                if want {
                    if let Some(b) = r.base.as_ref().filter(|b| Some(b.open.key()) != j.sent_base) {
                        add.push((b.open.clone(), b.data.clone(), true));
                        sent_base = Some(b.open.key());
                        sent_delta = None;
                    }
                }
                if let JState::Target { key, .. } = j.st {
                    if let Some(d) = r.delta.as_ref().filter(|d| d.open.key() == key && sent_delta != Some(key)) {
                        if sent_base == Some(d.open.base_key()) {
                            add.push((d.open.clone(), d.data.clone(), false));
                            sent_delta = Some(key);
                        }
                    }
                }
                if add.is_empty() {
                    continue;
                }
                let j = self.spect.seed.rooms.get_mut(&room).unwrap().joiners.get_mut(&spect).unwrap();
                j.sent_base = sent_base;
                j.sent_delta = sent_delta;
                let s = self.spect.seed.sess.get_mut(&sid).unwrap();
                for (open, data, base) in add {
                    if base {
                        // a newer base replaces an older one still queued (and the delta against it)
                        s.q.retain(|o| !matches!(o, Out::Box { opened: false, .. }));
                    }
                    s.q.push_back(Out::Box { open, data, off: 0, opened: false, base });
                }
            }
        }
    }

    /// 3.7 N-CILA (N-HOSTDONUS KI-2): the host still plays, but nobody sends its states any more (its lobby registration timed out,
    /// or its uploader's session is gone for good). After [`SEED_UP_GONE_US`] whoever still waits for an answer or a J hears
    /// HOST_GONE, the word every app knows: it plays from set 0. A new `SeedHost` before that serves them as if nothing happened.
    fn seed_up_gone(&mut self, now: u64, room: u32) {
        let up = self.spect.seed.rooms.get(&room).and_then(|r| r.uploader).and_then(|u| self.seed_sid(room, u));
        let Some(r) = self.spect.seed.rooms.get_mut(&room) else { return };
        if up.is_some() {
            r.up_gone_at = None;
            return;
        }
        if now <= *r.up_gone_at.get_or_insert(now) + SEED_UP_GONE_US {
            return;
        }
        let waiting: Vec<u8> = r.joiners.iter().filter(|(_, j)| matches!(j.st, JState::Asked | JState::Waiting)).map(|(k, _)| *k).collect();
        for spect in waiting {
            self.spect.seed.counters.cancelled += 1;
            self.seed_joiner_end(room, spect, JState::Cancelled, status::HOST_GONE, ST_CANCEL);
        }
    }

    /// `spect_flush_one`, before the link builds: move what the pacing allows from the session's seed queue into its
    /// link (STATUS records at once; containers while its unacked R bytes are below [`SEED_INFLIGHT_MAX`]).
    pub(super) fn seed_pump(&mut self, now: u64, sid: u64) {
        if !self.cfg.seed {
            return;
        }
        let per_s = if self.cfg.mode == mode::LAN { SEED_BYTES_PER_S_LAN } else { SEED_BYTES_PER_S };
        let crate::relay::Relay { spect, .. } = self;
        let Some(ss) = spect.seed.sess.get_mut(&sid) else { return };
        let Some(sess) = spect.sessions.get_mut(&sid) else { return };
        let mut done_target: Option<(u32, u32)> = None;
        for _ in 0..4096 {
            let Some(front) = ss.q.front_mut() else { break };
            let body = match front {
                Out::Rec(b) => b.clone(),
                Out::Box { open, data, off, opened, .. } => {
                    if sess.link.r_unacked_bytes() >= SEED_INFLIGHT_MAX {
                        break;
                    }
                    if !*opened {
                        ss.xfer = ss.xfer.wrapping_add(1);
                        open.xfer = ss.xfer;
                        SeedRec::Open(open.clone()).encode_body()
                    } else if *off < data.len() {
                        let end = (*off + SEED_DATA_MAX).min(data.len());
                        SeedRec::Data { xfer: open.xfer, offset: *off as u32, data: data[*off..end].to_vec() }.encode_body()
                    } else {
                        SeedRec::End { xfer: open.xfer, size: data.len() as u32 }.encode_body()
                    }
                }
            };
            let paced = matches!(front, Out::Box { .. });
            if paced {
                if !take_bytes(&mut spect.seed.bucket, now, SEED_BYTES_PER_S_RELAY, body.len()) {
                    break;
                }
                if !take_bytes(&mut ss.bucket, now, per_s, body.len()) {
                    refund(&mut spect.seed.bucket, body.len());
                    break;
                }
            }
            if sess.link.queue_r_raw(SPEC_SEED, &body, 0, now).is_err() {
                if paced {
                    refund(&mut spect.seed.bucket, body.len());
                    refund(&mut ss.bucket, body.len());
                }
                if let (Out::Box { opened: false, .. }, true) = (&*front, paced) {
                    ss.xfer = ss.xfer.wrapping_sub(1);
                }
                break;
            }
            spect.seed.counters.records_out += 1;
            spect.seed.counters.bytes_out += body.len() as u64;
            match front {
                Out::Rec(_) => {
                    ss.q.pop_front();
                }
                Out::Box { open, data, off, opened, base } => {
                    if !*opened {
                        *opened = true;
                    } else if *off < data.len() {
                        *off = (*off + SEED_DATA_MAX).min(data.len());
                    } else {
                        if !*base {
                            done_target = Some(open.key());
                        }
                        ss.q.pop_front();
                    }
                }
            }
        }
        let (room, sp) = (ss.room, ss.spect);
        if let Some(k) = done_target {
            if let Some(j) = spect.seed.rooms.get_mut(&room).and_then(|r| r.joiners.get_mut(&sp)) {
                if j.st == (JState::Target { key: k, sent: false }) {
                    j.st = JState::Target { key: k, sent: true };
                    self.events.push(RelayEvent::SpectState { room, spect: sp, state: ST_SENT });
                }
            }
        }
    }
}
