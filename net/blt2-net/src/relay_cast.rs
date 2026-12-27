//! 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`; owner ruling 354): the relay's part of watching a LAN room over the internet.
//! A child module of the spectator core (`relay_spect`), like `seed`, so every hook there is one line.
//!
//! A LAN room's host opts in ("cast"): its app watches its own LAN relay as a spectator (the LAN store, REJOIN-LAN) and
//! sends every record it receives (SPEC_OPEN, SPEC_ASSOC, SPEC_SETUP, SPEC_SETS, SPEC_EVENT) up to this relay on one
//! spectator-lane session, the *cast source*. Here those records fill the spectator store of a relay room that has no
//! members (the lobby's cast room, `crate::lobby::lobby_cast`), and the store's fan-out serves the internet watchers
//! exactly as it serves the spectators of a server room (same caps, same catch-up bounds, same records).
//!
//! - **Ticket.** `RelayCmd::CastSource` (the lobby, when the LAN host's match starts): the relay room becomes watchable
//!   with the match's watch8 and engine, and the source ticket (index [`CAST_SPECT`], never one of the 8 watcher
//!   indexes) is the only one whose session may send these records. Its HELLO is the spectator HELLO; it gives the room
//!   its build (watch8, ROM SHA-1), which every watcher's HELLO must match, as a server room's first member does.
//! - **Not a spectator.** The source is not counted in the 8 / 32 caps, never gets a SPEC_REQ answer or a stream (a
//!   SPEC_REQ from it is a protocol error), and its drop never touches the store (the next session it sends starts
//!   cleanly).
//! - **Ingest** (in R order): SPEC_OPEN opens a store session (SPLR v1 only, from set 0 only: a watcher rebuilds from
//!   the start; a resumed OPEN or an epoch already stored is skipped with its records); an earlier session still open
//!   gets a CLOSE first. SPEC_SETS must continue the session's sets (n consecutive, the session's codec); a gap ends the
//!   session (CLOSE) and the rest of it is skipped. SPEC_ASSOC / SPEC_SETUP / SPEC_EVENT (CLOSE, JOIN, LEFT, K1,
//!   HOST_STATUE, PARENT_LOST) are stored as they came; ROOM_END, NO_HISTORY and the REJOIN events are the LAN relay's
//!   words to its own spectator and are dropped. The store caps of §6 bound it (16 MiB per room, 64 MiB per relay).
//! - **Bounded.** The source may send [`CAST_BYTES_PER_S`] of record bodies per second on average (a live SPLR stream is a
//!   few kB/s; the LAN relay's catch-up for one spectator is 128 KiB/s at most); above it the session ends (BYE PROTOCOL).
//!
//! The members' path is untouched: a cast room has no member, and with `RelayConfig::lan_cast` off no source ticket
//! exists, so a cast record is the protocol error it always was.

use std::collections::{HashMap, HashSet, VecDeque};

use super::{take_bytes, Item, SessStore, SpectRoom, SpectTicket};
use crate::proto::crypto::Ticket;
use crate::proto::wire::mode;
use crate::relay::Relay;
use crate::spect_wire::*;

/// The source ticket's spectator index (outside 0..7: no watcher slot, no cap).
pub const CAST_SPECT: u8 = 0xFC;
/// The source's record bytes per second at most (bucket of a quarter second's worth).
pub const CAST_BYTES_PER_S: u64 = 256 << 10;

/// The relay's cast counters (tests, the report).
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct CastCounters {
    pub rooms: u64,
    pub sources_bound: u64,
    pub records: u64,
    pub record_bytes: u64,
    pub opens: u64,
    pub opens_skipped: u64,
    pub batches: u64,
    pub events: u64,
    pub events_dropped: u64,
    pub gaps: u64,
    pub skipped: u64,
    pub rate_drops: u64,
    pub protocol_drops: u64,
}

/// One cast room's ingest state.
#[derive(Default)]
struct CastRoom {
    /// the epoch whose records are skipped (a refused or broken session), until the next OPEN
    skip: Option<u32>,
    /// the epochs this room has opened (newest last, at most [`SEEN_MAX`]): a session is streamed once
    seen: VecDeque<u32>,
}

const SEEN_MAX: usize = 64;

#[derive(Default)]
pub struct CastState {
    rooms: HashMap<u32, CastRoom>,
    /// bound source sessions -> their relay room
    pub(super) sess: HashMap<u64, u32>,
    /// source tickets
    tickets: HashSet<[u8; 16]>,
    buckets: HashMap<u64, (f64, u64)>,
    pub counters: CastCounters,
}

impl Relay {
    /// `RelayCmd::CastSource`: relay room `room` (opened by the lobby without members) becomes a cast room watchable with
    /// `watch8` / `engine`, and `ticket` is its source's. Only on a dedicated relay with `--spectate on --lan-cast on`.
    /// A newer source ticket for the room replaces the older one (its session ends). Returns whether it applied.
    pub fn cast_source(&mut self, now: u64, room: u32, watch8: [u8; 8], engine: u8, ticket: Ticket) -> bool {
        if !self.cfg.spectate || !self.cfg.lan_cast || self.cfg.mode != mode::DEDICATED || !host_engine::valid(engine) {
            return false;
        }
        if !self.rooms.contains_key(&room) || self.tickets.contains_key(&ticket.id) || self.spect.tickets.contains_key(&ticket.id) {
            return false;
        }
        // the older source of this room goes
        let old: Vec<[u8; 16]> = self.spect.tickets.iter().filter(|(id, t)| t.room == room && self.spect.cast.tickets.contains(*id)).map(|(id, _)| *id).collect();
        for id in old {
            self.spect.cast.tickets.remove(&id);
            if let Some(t) = self.spect.tickets.remove(&id) {
                if let Some(sid) = t.live {
                    self.spect_drop(now, sid, super::SDrop::Replaced);
                }
            }
        }
        let r = self.spect.rooms.entry(room).or_insert_with(|| SpectRoom {
            watch8,
            sim8: None,
            host_engine: engine,
            slots: [None; 8],
            bss: Default::default(),
            pending_setup: None,
            next_serial: 1,
            sessions: VecDeque::new(),
            open: None,
            bytes: 0,
        });
        r.watch8 = watch8;
        r.host_engine = engine;
        if !self.spect.cast.rooms.contains_key(&room) {
            self.spect.cast.counters.rooms += 1;
        }
        self.spect.cast.rooms.entry(room).or_default();
        self.spect.cast.tickets.insert(ticket.id);
        self.spect.tickets.insert(
            ticket.id,
            SpectTicket {
                ticket,
                room,
                spect: CAST_SPECT,
                live: None,
                last_hello_ms: 0,
                retired: VecDeque::new(),
                bucket: (0.0, 0),
                fail_bucket: (0.0, 0),
                rejoin: None,
                seed: 0,
            },
        );
        true
    }

    /// The cast counters (tests, stats).
    pub fn cast_counters(&self) -> &CastCounters {
        &self.spect.cast.counters
    }

    /// A ticket id is a cast source's.
    pub(super) fn cast_ticket(&self, tid: &[u8; 16]) -> bool {
        self.spect.cast.tickets.contains(tid)
    }

    /// A session is a cast source.
    pub(super) fn cast_session(&self, sid: u64) -> bool {
        self.spect.cast.sess.contains_key(&sid)
    }

    /// The source's HELLO verified: the room takes its build (watch8, ROM SHA-1) when no build is known, so the
    /// watchers' HELLOs are checked against it. False = the HELLO names another watch8 than the room's (REJECT BUILD).
    pub(super) fn cast_hello_build(&mut self, room_id: u32, watch8: [u8; 8], rom: [u8; 20]) -> bool {
        if self.spect.rooms.get(&room_id).map(|r| r.watch8) != Some(watch8) {
            return false;
        }
        if let Some(room) = self.rooms.get_mut(&room_id) {
            match room.build {
                None => room.build = Some((watch8, rom)),
                Some((_, r)) if r != rom => return false,
                _ => {}
            }
        }
        true
    }

    /// The source session `sid` of `room_id` was bound.
    pub(super) fn cast_bound(&mut self, sid: u64, room_id: u32) {
        self.spect.cast.sess.insert(sid, room_id);
        self.spect.cast.counters.sources_bound += 1;
    }

    /// A spectator session ended (any): forget it when it was a source.
    pub(super) fn cast_gone(&mut self, sid: u64) {
        self.spect.cast.sess.remove(&sid);
        self.spect.cast.buckets.remove(&sid);
    }

    /// `close_room`: the room's cast state goes (its tickets go with the spectator tickets).
    pub(super) fn cast_close_room(&mut self, room_id: u32) {
        if self.spect.cast.rooms.remove(&room_id).is_some() {
            let ids: Vec<[u8; 16]> = self.spect.tickets.iter().filter(|(_, t)| t.room == room_id).map(|(id, _)| *id).collect();
            for id in ids {
                self.spect.cast.tickets.remove(&id);
            }
            self.spect.cast.sess.retain(|_, r| *r != room_id);
        }
    }

    /// One record from source `sid`, in R order. False = a protocol error (the caller ends the session).
    pub(super) fn cast_rx(&mut self, now: u64, sid: u64, rec: SpectRecord) -> bool {
        let Some(&room_id) = self.spect.cast.sess.get(&sid) else {
            self.spect.cast.counters.protocol_drops += 1;
            return false;
        };
        let body_len = rec.encode_body().len();
        {
            let b = self.spect.cast.buckets.entry(sid).or_insert((0.0, 0));
            if !take_bytes(b, now, CAST_BYTES_PER_S, body_len) {
                self.spect.cast.counters.rate_drops += 1;
                return false;
            }
        }
        self.spect.cast.counters.records += 1;
        self.spect.cast.counters.record_bytes += body_len as u64;
        match rec {
            SpectRecord::Req(_) => {
                self.spect.cast.counters.protocol_drops += 1;
                return false;
            }
            SpectRecord::Open(o) => self.cast_open(now, room_id, o),
            SpectRecord::Sets(s) => self.cast_sets(room_id, s),
            SpectRecord::Assoc(a) => {
                if self.cast_live(room_id, a.ds_epoch) {
                    self.spect_push(room_id, Item::Assoc(a));
                }
            }
            SpectRecord::Setup(x) => {
                if self.cast_live(room_id, x.ds_epoch) {
                    self.spect_push(room_id, Item::Setup { at_n: x.at_n, block: x.block });
                }
            }
            SpectRecord::Event(e) => self.cast_event(room_id, e),
        }
        self.spect_bound(room_id);
        true
    }

    /// The open store session of a cast room has this epoch and its records are not skipped.
    fn cast_live(&mut self, room_id: u32, epoch: u32) -> bool {
        if self.spect.cast.rooms.get(&room_id).and_then(|c| c.skip) == Some(epoch) {
            self.spect.cast.counters.skipped += 1;
            return false;
        }
        let ok = self.spect.rooms.get(&room_id).and_then(|r| r.open.and_then(|s| r.store(s))).map_or(false, |st| st.open.ds_epoch == epoch && !st.closed);
        if !ok {
            self.spect.cast.counters.skipped += 1;
        }
        ok
    }

    /// Close the open store session of a cast room with CLOSE (`reason` 0: the source's stream of it ended).
    fn cast_end_open(&mut self, room_id: u32) {
        let open = self.spect.rooms.get(&room_id).and_then(|r| r.open.and_then(|s| r.store(s)).map(|st| (st.open.ds_epoch, st.live_n())));
        if let Some((epoch, n)) = open {
            self.spect_push(room_id, Item::Event(SpecEvent { ds_epoch: epoch, n, kind: ev::CLOSE, aid: ev::NO_AID, reason: 0, arg: 0 }));
            self.cast_closed(room_id);
        }
    }

    fn cast_closed(&mut self, room_id: u32) {
        if let Some(r) = self.spect.rooms.get_mut(&room_id) {
            if let Some(st) = r.open_store_mut() {
                st.closed = true;
            }
            r.open = None;
        }
        self.spect_gc(room_id);
    }

    fn cast_open(&mut self, now: u64, room_id: u32, o: SpecOpen) {
        self.spect.cast.counters.opens += 1;
        self.cast_end_open(room_id);
        let dup = self.spect.rooms.get(&room_id).map_or(true, |r| r.sessions.iter().any(|s| s.open.ds_epoch == o.ds_epoch))
            || self.spect.cast.rooms.get(&room_id).map_or(true, |c| c.seen.contains(&o.ds_epoch));
        if dup || o.codec != CODEC_SPLR1 || o.first_n != 0 || o.spec_flags & open_flags::RESUME != 0 {
            self.spect.cast.counters.opens_skipped += 1;
            if let Some(c) = self.spect.cast.rooms.get_mut(&room_id) {
                c.skip = Some(o.ds_epoch);
            }
            return;
        }
        if let Some(c) = self.spect.cast.rooms.get_mut(&room_id) {
            c.skip = None;
            c.seen.push_back(o.ds_epoch);
            if c.seen.len() > SEEN_MAX {
                c.seen.pop_front();
            }
        }
        let enc = (self.spect.encoder)();
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let serial = r.next_serial;
        r.next_serial += 1;
        let open = SpecOpen { first_n: 0, live_n: 0, spec_flags: 0, ..o };
        let st = SessStore {
            serial,
            open,
            open_us: now,
            newest: None,
            closed: false,
            broken: false,
            items: VecDeque::new(),
            base: 0,
            enc,
            batch: None,
            chunk: None,
            fresh_chunk: false,
            setups: Vec::new(),
            assocs: Vec::new(),
            events: 0,
            bytes: 0,
        };
        r.sessions.push_back(st);
        r.open = Some(serial);
        spect.counters.sessions_captured += 1;
    }

    fn cast_sets(&mut self, room_id: u32, s: SpecSets) {
        if !self.cast_live(room_id, s.ds_epoch) {
            return;
        }
        let ok = {
            let r = self.spect.rooms.get(&room_id);
            let st = r.and_then(|r| r.open.and_then(|x| r.store(x)));
            st.map_or(false, |st| {
                let next = st.newest.map_or(0, |n| n.wrapping_add(1));
                s.count > 0 && s.first_n == next && s.codec == st.open.codec && (s.first_n % CHUNK_SETS + s.count as u32) <= CHUNK_SETS
            })
        };
        if !ok {
            // a gap or a foreign batch: the watchers could not rebuild past it; the session ends here
            self.spect.cast.counters.gaps += 1;
            self.cast_end_open(room_id);
            if let Some(c) = self.spect.cast.rooms.get_mut(&room_id) {
                c.skip = Some(s.ds_epoch);
            }
            return;
        }
        let Relay { spect, .. } = self;
        let Some(r) = spect.rooms.get_mut(&room_id) else { return };
        let Some(st) = r.open_store_mut() else { return };
        st.newest = Some(s.first_n + s.count as u32 - 1);
        let mut data = s.data;
        data.shrink_to_fit();
        let before = st.bytes;
        st.push_item(Item::Batch { first_n: s.first_n, count: s.count, flags: s.flags, t_us: s.t_us, data }, &mut spect.counters);
        let add = st.bytes - before;
        r.bytes += add;
        spect.store_bytes += add;
        spect.cast.counters.batches += 1;
    }

    fn cast_event(&mut self, room_id: u32, e: SpecEvent) {
        match e.kind {
            ev::CLOSE | ev::JOIN | ev::LEFT | ev::K1 | ev::HOST_STATUE | ev::PARENT_LOST => {}
            _ => {
                self.spect.cast.counters.events_dropped += 1;
                return;
            }
        }
        if !self.cast_live(room_id, e.ds_epoch) {
            return;
        }
        let close = e.kind == ev::CLOSE;
        self.spect_push(room_id, Item::Event(e));
        self.spect.cast.counters.events += 1;
        if close {
            self.cast_closed(room_id);
        }
    }
}
