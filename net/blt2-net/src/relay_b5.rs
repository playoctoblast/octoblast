//! B5-1 (3.5): the relay's half of the server's replay store (`crate::replay_store`; B5 addendum
//! `docs/v35/B5_PROTOCOL.md`). A child module of `relay::spect`, so it reads the spectator store directly.
//!
//! When a DataSharing session of a watchable room ends (its CLOSE, or the room closing while it is open) and the
//! server records (`Relay::replays_enable`, `blt2-server --replays on`), the session's store items are copied into a
//! [`Capture`] (moved out of the store when no spectator still streams that session, which the store would drop right
//! after anyway; copied otherwise), sanitised on the spot (friend tokens zeroed, virtual MACs, no SSIDs or lobby request data: SEY §13;
//! B5-FMT2: one stable virtual MAC per device for the whole room, `replay_store::stable_mac`),
//! and parked in a small queue that the relay loop hands to the writer thread. That is all the relay thread does: no
//! decoding, no hashing, no file. A session whose store lost its head (the 16 MiB room cap pruned it) or broke (lost
//! pending sets, a set the codec refused) is not handed over (a replay must start at set 0). With the switch off
//! nothing here runs and nothing is counted.

use super::*;
use crate::replay_points::{PointBox, FULL_EVERY, MATCH_MAX, POINTS_MAX, RECORD, TRAILER};
use crate::replay_store::{sanitize_assoc_stable, sanitize_setup, Capture, PointMsg, END_CLOSE, END_ROOM_CLOSED, INFLIGHT_BYTES_MAX};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;

/// Captures parked on the relay between two drains of the relay loop (bytes of the stores they hold). B5-FMT2: this is
/// the budget shared with the writer queue (`replay_store::INFLIGHT_BYTES_MAX`) when the server gave the relay the
/// queue's counter (`replays_share_budget`); without it (tests, tools) the relay's own parked captures alone count.
pub const B5_PENDING_MAX: usize = INFLIGHT_BYTES_MAX;

#[derive(Default)]
pub(super) struct B5State {
    on: bool,
    out: Vec<Capture>,
    out_bytes: usize,
    /// B5-FMT2: the writer queue's byte counter (the shared in-flight budget)
    queue: Option<Arc<AtomicUsize>>,
    /// B5-FMT2: per relay room, the real MACs in the order the room's captures first showed them: device k (1-based) is
    /// stored as `stable_mac(k)` in every table of every session of the room. Memory only; dropped when the room closes.
    macs: HashMap<u32, Vec<[u8; 6]>>,
    /// entries beyond `STABLE_MACS_MAX` devices in one room (stored with the format-1 virtual MAC)
    pub(super) mac_overflow: u64,
    /// GEC-1: per relay room, the newcomers' seats of its matches (ds_epoch, aid, name; `RelayCmd::TakerName`); dropped
    /// when the room closes
    joined: HashMap<u32, Vec<(u32, u8, String)>>,
    /// 3.6 DURUM-TEKRAR (IZLE/FMT2-2): keep the round-start containers (`replay_points_enable`; default off)
    points_on: bool,
    /// G-SUNUCU-NOKTA: per relay room, the point stream of its recorded session (keys only, and the one round start
    /// that waits for its replay point); the points themselves go to the writer at once (`points_out`)
    points: HashMap<u32, PointTrack>,
    /// points (and stream ends) for the writer, drained by the relay loop before the captures
    points_out: Vec<PointMsg>,
    /// points handed to the writer
    pub(super) points_sent: u64,
    /// round starts / replay points not kept (a stream over [`MATCH_MAX`] / [`POINTS_MAX`], an old key)
    pub(super) points_dropped: u64,
    /// 3.6 G-ONE-CIKAN: per relay room, the voice activity markers of its recorded session (`RelayCmd::VoiceTalk`)
    talk: HashMap<u32, TalkTrack>,
}

/// 3.6 G-ONE-CIKAN: who talked when in one room's DataSharing session (`crate::replay_talk`, the capture's `talk`).
struct TalkTrack {
    epoch: u32,
    /// the aids talking now (bit = aid)
    mask: u8,
    /// (set n, aids talking from it on), n non-decreasing
    marks: Vec<(u32, u8)>,
}

/// G-SUNUCU-NOKTA: what the relay knows of one room's point stream (the writer holds the file, `replay_store`).
struct PointTrack {
    epoch: u32,
    /// the newest point handed to the writer: (set, state SHA-256); None = none yet, or one was lost on the way
    last: Option<(u32, [u8; 32])>,
    /// points since the newest full one
    since_full: u32,
    /// the newest round start (full R, shared with the seed store) not handed over yet: its replay point may come
    pending: Option<PointBox>,
    count: usize,
    bytes: u64,
}

impl PointTrack {
    fn new(epoch: u32) -> Self {
        PointTrack { epoch, last: None, since_full: 0, pending: None, count: 0, bytes: crate::replay_points::HEAD as u64 }
    }
}

fn state_sha(data: &[u8]) -> [u8; 32] {
    data[crate::seed_wire::BOX_STATE_SHA].try_into().unwrap()
}

impl B5State {
    /// Hand one point of `room` to the writer (a full one restarts the delta count). False when the stream is full.
    fn point_emit(&mut self, room: u32, p: PointBox, full: bool) -> bool {
        let Some(t) = self.points.get_mut(&room) else { return false };
        let add = (RECORD + p.data.len()) as u64;
        if t.count >= POINTS_MAX || t.bytes + add + TRAILER as u64 > MATCH_MAX || t.last.is_some_and(|(n, _)| n >= p.n) {
            self.points_dropped += 1;
            return false;
        }
        t.last = Some((p.n, state_sha(&p.data)));
        t.since_full = if full { 0 } else { t.since_full + 1 };
        t.count += 1;
        t.bytes += add;
        self.points_sent += 1;
        self.points_out.push(PointMsg::Point { room, point: p });
        true
    }

    /// The session's capture is made (`Some`: the capture names the room's stream) or not (the stream is dropped): the
    /// waiting round start goes first, then the room's track ends either way.
    fn points_close(&mut self, room: u32, ds_epoch: Option<u32>) -> Option<u32> {
        let t = self.points.get_mut(&room)?;
        let take = ds_epoch == Some(t.epoch);
        if take {
            if let Some(p) = t.pending.take() {
                self.point_emit(room, p, true);
            }
        }
        let t = self.points.remove(&room)?;
        if take && t.count > 0 {
            Some(room)
        } else {
            if t.count > 0 {
                self.points_out.push(PointMsg::Abort { room });
            }
            None
        }
    }
}

impl Relay {
    /// B5-1: record the internet matches (the server's `--replays on`). Only a dedicated relay with `--spectate on`
    /// records (the recording is the spectator store's); otherwise this stays off. 3.7 P-YEREL: a LAN relay with the set
    /// store (`--rejoin on`, the desktop host's child) records too, into the host's own folder, so that the host can upload a
    /// match to the internet server (`crate::replay_upload`); the LAN lobby never lists or serves them.
    pub fn replays_enable(&mut self, on: bool) {
        let lan_host = self.cfg.mode == mode::LAN && self.cfg.rejoin;
        self.spect.b5.on = on && self.cfg.spectate && (self.cfg.mode == mode::DEDICATED || lan_host);
    }

    pub fn replays_on(&self) -> bool {
        self.spect.b5.on
    }

    /// 3.6 DURUM-TEKRAR (IZLE/FMT2-2, `blt2-server --replay-points on`): keep the round-start containers of the recorded
    /// sessions and hand them over with the capture (the writer stores them as `<id>.b5p`). Only while the server
    /// records; off by default, and then nothing is kept and the `.b5r` is the file it always was.
    pub fn replay_points_enable(&mut self, on: bool) {
        self.spect.b5.points_on = on && self.spect.b5.on;
        if !self.spect.b5.points_on {
            let rooms: Vec<u32> = self.spect.b5.points.keys().copied().collect();
            for r in rooms {
                self.spect.b5.points_close(r, None);
            }
        }
    }

    pub fn replay_points_on(&self) -> bool {
        self.spect.b5.points_on
    }

    /// (points handed to the writer, points not kept, rooms with a stream now, round starts waiting for their replay point)
    pub fn replay_points_counts(&self) -> (u64, u64, usize, usize) {
        let b5 = &self.spect.b5;
        (b5.points_sent, b5.points_dropped, b5.points.len(), b5.points.values().filter(|t| t.pending.is_some()).count())
    }

    /// The points (and stream ends) since the last call; the relay loop hands them to the writer BEFORE the captures of
    /// the same turn (a capture finishes its room's stream).
    pub fn take_replay_points(&mut self) -> Vec<PointMsg> {
        std::mem::take(&mut self.spect.b5.points_out)
    }

    /// The writer queue refused a point of `room` (full): the stream lacks it, so the next point must be a full one.
    pub fn replay_point_lost(&mut self, room: u32) {
        if let Some(t) = self.spect.b5.points.get_mut(&room) {
            t.last = None;
            self.spect.b5.points_dropped += 1;
        }
    }

    /// G-SUNUCU-NOKTA: the newest point of `room`'s stream (ds_epoch, set, state SHA-256): the base a replay point must
    /// name. None without a stream, or after a lost point.
    pub(super) fn b5_point_last(&self, room: u32) -> Option<(u32, u32, [u8; 32])> {
        let t = self.spect.b5.points.get(&room)?;
        t.last.map(|(n, s)| (t.epoch, n, s))
    }

    /// 3.7 R-TEKRAR (H-376): the key of the round start that waits for its replay point (`b5_point`), if one waits. A
    /// replay point is taken only for it: without that a host could stream P points against its own previous point
    /// after a single R and fill the match's file up to [`MATCH_MAX`] (P20-P1).
    pub(super) fn b5_point_waiting(&self, room: u32) -> Option<(u32, u32)> {
        let t = self.spect.b5.points.get(&room)?;
        t.pending.as_ref().map(|p| (p.ds_epoch, p.n))
    }

    /// `seed_end`: an R container was stored for `room` (its key and bytes; shared with the seed store, not copied).
    /// G-SUNUCU-NOKTA policy: the first round start of a stream (or the first after a lost point) is written full at
    /// once; a later one waits for the host's replay point of the same key (`b5_replay_point`) and is written full only
    /// when that never comes (the next round start, or the capture, flushes it) or when [`FULL_EVERY`] says so.
    pub(super) fn b5_point(&mut self, room: u32, ds_epoch: u32, n: u32, data: &Arc<Vec<u8>>) {
        let b5 = &mut self.spect.b5;
        if !b5.points_on {
            return;
        }
        // a new session of the room: the older session's stream never reaches a capture
        if b5.points.get(&room).is_some_and(|t| t.epoch != ds_epoch) {
            b5.points_close(room, None);
        }
        let t = b5.points.entry(room).or_insert_with(|| PointTrack::new(ds_epoch));
        if t.last.is_some_and(|(l, _)| l >= n) || t.pending.as_ref().is_some_and(|p| p.n > n) {
            b5.points_dropped += 1;
            return;
        }
        let older = t.pending.take().filter(|p| p.n < n);
        let first = t.last.is_none() && older.is_none();
        let r = PointBox { ds_epoch, n, data: data.clone() };
        if let Some(p) = older {
            b5.point_emit(room, p, true);
        }
        if first {
            b5.point_emit(room, r, true);
        } else if let Some(t) = b5.points.get_mut(&room) {
            t.pending = Some(r);
        }
    }

    /// `seed_end`: the host's replay point of `room` (a delta of round start `n` against the stream's newest point; its
    /// checks are done; 3.7 R-TEKRAR: only for the round start `n` that waits, `b5_point_waiting`). Returns whether the
    /// stream took it (as the delta, or as its round start in full when [`FULL_EVERY`] says a full one is due).
    pub(super) fn b5_replay_point(&mut self, room: u32, ds_epoch: u32, n: u32, data: &Arc<Vec<u8>>) -> bool {
        let b5 = &mut self.spect.b5;
        if !b5.points_on {
            return false;
        }
        let Some(t) = b5.points.get_mut(&room) else { return false };
        let base_ok = t.epoch == ds_epoch
            && crate::seed_wire::box_head(data).is_some_and(|h| t.last.is_some_and(|(ln, ls)| h.base_n == ln && data[crate::seed_wire::BOX_BASE_SHA] == ls));
        // 3.7 R-TEKRAR (H-376): only the replay point of the round start that waits (same key); a P without its R is dropped
        if !base_ok || !t.pending.as_ref().is_some_and(|p| p.n == n) {
            b5.points_dropped += 1;
            return false;
        }
        let pending = t.pending.take();
        let due = t.since_full + 1 >= FULL_EVERY;
        match pending {
            Some(r) if due => b5.point_emit(room, r, true),
            _ => b5.point_emit(room, PointBox { ds_epoch, n, data: data.clone() }, false),
        }
    }

    /// B5-FMT2: count the writer queue's bytes (`ReplaySink::budget_handle`) with the relay's parked captures against the
    /// one in-flight budget.
    pub fn replays_share_budget(&mut self, queued: Arc<AtomicUsize>) {
        self.spect.b5.queue = Some(queued);
    }

    /// B5-FMT2: association entries stored with the format-1 virtual MAC because a room had more devices than the map holds.
    /// GEC-1 (BOT1-4 / MB5-1): newcomer `name` plays seat `aid` of room `room`'s running DataSharing session; its
    /// capture names the seat. Nothing while the server does not record.
    pub fn set_taker_name(&mut self, room: u32, aid: u8, name: &str) {
        if !self.spect.b5.on || aid == 0 || aid > 7 {
            return;
        }
        let Some(epoch) = self.rooms.get(&room).and_then(|r| r.ds.as_ref()).map(|d| d.epoch) else { return };
        let v = self.spect.b5.joined.entry(room).or_default();
        v.retain(|(e, a, _)| !(*e == epoch && *a == aid));
        if v.len() < 64 {
            v.push((epoch, aid, name.chars().take(64).collect()));
        }
    }

    /// 3.6 G-ONE-CIKAN (`docs/v36/G-ONE-CIKAN-1.md`): the voice thread says who talks now in lobby room `room_name`
    /// (bit = lobby slot). The relay room of that name with a DataSharing session being recorded keeps a marker at the
    /// session's newest set when the talking aids changed; its capture carries them (`<id>.b5t`). Nothing while the server
    /// does not record, outside a session, or for a slot without a seat.
    pub fn voice_talk(&mut self, room_name: &str, slots: u8) {
        if !self.spect.b5.on {
            return;
        }
        let Some((id, aids)) = self
            .rooms
            .iter()
            .filter(|(_, r)| r.name == room_name && r.ds.is_some())
            .max_by_key(|(id, _)| **id)
            .map(|(id, r)| {
                let mut aids = 0u8;
                for s in 0..8 {
                    if (slots >> s) & 1 == 0 {
                        continue;
                    }
                    let aid = if r.slot_role[s] == Some(role::PARENT) { Some(0) } else { r.slot_aid[s] };
                    if let Some(a) = aid.filter(|a| *a < 8) {
                        aids |= 1 << a;
                    }
                }
                (*id, aids)
            })
        else {
            return;
        };
        let Some(sr) = self.spect.rooms.get(&id) else { return };
        let Some(serial) = sr.open else { return };
        let Some(st) = sr.sessions.iter().find(|s| s.serial == serial) else { return };
        let (epoch, n) = (st.open.ds_epoch, st.newest.unwrap_or(0));
        let t = self.spect.b5.talk.entry(id).or_insert_with(|| TalkTrack { epoch, mask: 0, marks: Vec::new() });
        if t.epoch != epoch {
            *t = TalkTrack { epoch, mask: 0, marks: Vec::new() };
        }
        if aids == t.mask {
            return;
        }
        t.mask = aids;
        let room_left = t.marks.len() < crate::replay_talk::ENTRIES_MAX - 1;
        match t.marks.last_mut() {
            Some(l) if l.0 == n => l.1 = aids,
            _ if room_left => t.marks.push((n, aids)),
            _ => {}
        }
    }

    pub fn replay_mac_overflow(&self) -> u64 {
        self.spect.b5.mac_overflow
    }

    /// B5-FMT2 (tests): the stable-MAC map of a room (how many devices it holds).
    pub fn replay_room_devices(&self, room_id: u32) -> usize {
        self.spect.b5.macs.get(&room_id).map_or(0, |m| m.len())
    }

    /// The captures made since the last call (the relay loop offers them to the writer).
    pub fn take_replay_captures(&mut self) -> Vec<Capture> {
        self.spect.b5.out_bytes = 0;
        std::mem::take(&mut self.spect.b5.out)
    }

    /// `spect_ds_close`, after the CLOSE event: the session's store.
    pub(super) fn b5_session_end(&mut self, room_id: u32) {
        if self.spect.b5.on {
            self.b5_capture(room_id, END_CLOSE);
        }
    }

    /// `spect_close_room`, before the store goes: a session still open (no CLOSE) with its open batch closed.
    pub(super) fn b5_room_closing(&mut self, room_id: u32) {
        if !self.spect.b5.on {
            return;
        }
        let open = self.spect.rooms.get(&room_id).and_then(|r| r.open).is_some();
        if open {
            self.spect_cut(room_id);
            self.b5_capture(room_id, END_ROOM_CLOSED);
        }
        self.spect.b5.macs.remove(&room_id); // B5-FMT2: the room's real MACs leave the memory with the room
        self.spect.b5.joined.remove(&room_id); // GEC-1
        self.spect.b5.talk.remove(&room_id); // 3.6 G-ONE-CIKAN
        self.spect.b5.points_close(room_id, None); // G-SUNUCU-NOKTA: a stream no capture took is dropped
    }

    /// The session's capture, then its point stream: finished by the capture, or dropped without one.
    fn b5_capture(&mut self, room_id: u32, end: u8) {
        if !self.b5_capture_session(room_id, end) {
            self.spect.b5.points_close(room_id, None);
        }
    }

    fn b5_capture_session(&mut self, room_id: u32, end: u8) -> bool {
        let serial = match self.spect.rooms.get(&room_id).and_then(|r| r.open) {
            Some(s) => s,
            None => return false,
        };
        // a spectator still streaming this session needs its items: copy them; otherwise take them (the store drops a
        // closed session nobody streams at once, and the whole room store when the room closes)
        let streamed = self.spect.sessions.values().any(|s| s.room == room_id && matches!(s.state, SState::Stream { serial: x, .. } if x == serial));
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return false };
        let watch8 = r.watch8;
        let sim8 = r.sim8; // REPLAY-SIMID
        let Some(st) = r.sessions.iter_mut().find(|s| s.serial == serial) else { return false };
        if st.items.is_empty() || st.newest.is_none() {
            return false;
        }
        if st.broken || st.base != 0 {
            spect.counters.b5_incomplete += 1;
            return false;
        }
        let bytes = st.bytes;
        let queued = spect.b5.queue.as_ref().map_or(0, |q| q.load(Ordering::Acquire));
        if queued + spect.b5.out_bytes + bytes > B5_PENDING_MAX {
            spect.counters.b5_dropped += 1;
            return false;
        }
        let ds = st.open.ds_epoch;
        let codec = st.open.codec;
        let items: Vec<Item> = if streamed {
            st.items.iter().cloned().collect()
        } else {
            // the store's accounting follows the items out
            st.bytes = 0;
            r.bytes -= bytes;
            spect.store_bytes -= bytes;
            std::mem::take(&mut st.items).into()
        };
        let open = st.open.clone();
        let newest = st.newest;
        let map = spect.b5.macs.entry(room_id).or_default();
        let mut overflow = 0u64;
        let records = items
            .into_iter()
            .map(|it| match it {
                Item::Batch { first_n, count, flags, t_us, data } => {
                    SpectRecord::Sets(SpecSets { ds_epoch: ds, first_n, count, flags, codec, t_us, live_n: 0, data })
                }
                Item::Setup { at_n, mut block } => {
                    sanitize_setup(&mut block);
                    SpectRecord::Setup(SpecSetup { ds_epoch: ds, at_n, block })
                }
                Item::Assoc(mut a) => {
                    overflow += sanitize_assoc_stable(&mut a, map) as u64;
                    SpectRecord::Assoc(a)
                }
                Item::Event(e) => SpectRecord::Event(e),
            })
            .collect();
        spect.b5.mac_overflow += overflow;
        // GEC-1: the newcomers of this session
        let joined = spect
            .b5
            .joined
            .get(&room_id)
            .map(|v| v.iter().filter(|(e, _, _)| *e == ds).map(|(_, a, n)| crate::proto::lobby::ReplayPlayer { aid: *a, name: n.clone() }).collect())
            .unwrap_or_default();
        // G-SUNUCU-NOKTA: the session's point stream (already on its way to the writer, point by point) ends with it
        let points_room = spect.b5.points_close(room_id, Some(ds));
        // 3.6 G-ONE-CIKAN: the session's voice markers (a talk still going on ends at its newest set)
        let talk = match spect.b5.talk.remove(&room_id) {
            Some(mut t) if t.epoch == ds => {
                if let (true, Some(n)) = (t.mask != 0, newest) {
                    match t.marks.last_mut() {
                        Some(l) if l.0 == n => l.1 = 0,
                        _ => t.marks.push((n, 0)),
                    }
                }
                t.marks
            }
            _ => Vec::new(),
        };
        let cap = Capture { open, records, last_n: newest, end, watch8, sim8, bytes, joined, points_room, talk };
        spect.b5.out_bytes += cap.bytes;
        spect.b5.out.push(cap);
        spect.counters.b5_captures += 1;
        true
    }
}
