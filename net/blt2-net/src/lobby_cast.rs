//! 3.7 P-LANCAST (`docs/v37/P-LANCAST.md`, owner ruling 354): the lobby side of watching a LAN room over the internet. A
//! child module of `lobby_spect` (like `lobby_seed`), so it reads the spectator registrations directly and its hooks in
//! `lobby.rs` stay one line each.
//!
//! **On a LAN server (the room's own lobby, with the set store: `--rejoin on`).** `CastHost on` from the room's owner
//! registers its app as the room's *cast registration*: an ordinary spectator registration (index, token, PollSpectate,
//! the ticket at every StartGame whose parent sent the same watch identity), marked in [`RoomSpect`] so it is never
//! counted or listed as a spectator. While it exists every member's room state carries `cast: true` (the badge: everyone
//! in the room sees that its matches can be watched over the internet); `cast_ok: true` tells the owner's app it may turn
//! it on. `CastHost off`, `LeaveSpectate`, 30 s without PollSpectate, or the owner leaving the room end it.
//!
//! **On the dedicated server (`--lan-cast on`, with `--spectate on`).** The LAN host's app opens a *cast room* with
//! `CastOpen`: watch-only (no seats, no join, no "Yerine geç"), named as the LAN room, with the LAN room's player names,
//! listed by `ListCasts` (the RoomList says how many with `cast_rooms`). `CastPoll` keeps it (30 s), updates the names and
//! follows the LAN room's matches: a new `match_n` while `in_game` opens a memberless relay room (`RelayCmd::OpenRoom` with
//! no members, then `RelayCmd::CastSource`: the match's watch8 and engine and the source's ticket, returned in the answer's
//! `launch`), and every registered watcher of that watch gets its ticket, as at a server room's StartGame; `in_game` false
//! closes the relay room (the watchers' registrations wait for the next match). Watchers use the spectators' requests
//! unchanged (`SpectateRoom` "now" / "next", `PollSpectate`, `LeaveSpectate`), at most 8 per cast room and 32 per server
//! counted with the server rooms' spectators. Cast rooms count against `max_rooms` and, per source address, against
//! `max_rooms_per_ip` (a cast room is a hosted room).
//!
//! Personal data: the names are cleaned as player names; nothing here is logged but the room id and counts.

use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::mpsc::Sender;
use std::time::{Duration, Instant};

use super::super::{clean_name, clean_text, ct_eq, err, token, Lobby};
use super::{watch8, Spectator, ERR_SPECT_BUILD, ERR_SPECT_FULL, ERR_SPECT_NOT_FOUND, ERR_SPECT_SERVER_FULL, SPECT_POLL_TIMEOUT};
use crate::proto::crypto::Ticket;
use crate::proto::lobby::*;
use crate::server::RelayCmd;
use crate::spect_wire::{SPECT_PER_ROOM, SPECT_PER_SERVER};

/// A cast room silent this long closes (the host polls about once a second).
pub const CAST_POLL_TIMEOUT: Duration = Duration::from_secs(30);
/// Player names a cast room shows at most (a LAN room has 8 seats).
pub const CAST_PLAYERS_MAX: usize = 8;

/// Refusals (ASCII Turkish like the lobby's other lines; the app shows its own text by the code).
pub const ERR_CAST_OFF: &str = "Bu sunucu yerel oda yayini almiyor.";
pub const ERR_CAST_FULL: &str = "Sunucuda yayin yeri yok.";
pub const ERR_CAST_BAD: &str = "Gecersiz yayin istegi.";
pub const ERR_CAST_NOT_FOUND: &str = "Yayin bulunamadi.";
pub const ERR_CAST_NOT_HOST: &str = "Yayini yalniz oda sahibi acar.";

/// The `Error.code` of one of the messages above.
pub fn cast_code(message: &str) -> Option<&'static str> {
    Some(match message {
        ERR_CAST_OFF => CAST_OFF,
        ERR_CAST_FULL => CAST_FULL,
        ERR_CAST_BAD => CAST_BAD,
        ERR_CAST_NOT_FOUND => CAST_NOT_FOUND,
        ERR_CAST_NOT_HOST => CAST_NOT_HOST,
        _ => return None,
    })
}

/// One internet watcher of a cast room.
struct Watcher {
    idx: u8,
    /// its name (kept for the server's own view; a cast room lists no watcher names)
    #[allow(dead_code)]
    name: String,
    token: String,
    watch: String,
    last_poll: Instant,
    ticket: Option<(Ticket, u32)>,
}

/// One cast room (dedicated server).
pub(crate) struct CastRoom {
    room_id: String,
    room_name: String,
    host_name: String,
    players: Vec<String>,
    token: String,
    peer: IpAddr,
    /// the LAN match's watch identity (64 hex) and engine index
    watch: String,
    engine: u8,
    last_poll: Instant,
    /// the LAN match the relay room belongs to, and when it started here
    match_n: Option<u32>,
    started: Option<Instant>,
    relay_room: Option<u32>,
    src_ticket: Option<Ticket>,
    watchers: Vec<Watcher>,
}

/// The dedicated server's cast rooms (a field of `Lobby`).
#[derive(Default)]
pub(crate) struct Casts {
    rooms: HashMap<String, CastRoom>,
}

impl Casts {
    pub(crate) fn has(&self, room_id: &str) -> bool {
        self.rooms.contains_key(room_id)
    }
    pub(crate) fn len(&self) -> usize {
        self.rooms.len()
    }
    /// Watchers registered in all cast rooms (they count toward the server's 32 with the rooms' spectators).
    pub(crate) fn watchers(&self) -> usize {
        self.rooms.values().map(|r| r.watchers.len()).sum()
    }
    /// Cast rooms opened from `ip`'s source (F6 key).
    pub(crate) fn from_ip(&self, ip: IpAddr) -> usize {
        let k = crate::util::limit_key(ip);
        self.rooms.values().filter(|r| crate::util::limit_key(r.peer) == k).count()
    }
}

impl CastRoom {
    fn in_game(&self) -> bool {
        self.relay_room.is_some()
    }

    fn summary(&self) -> CastSummary {
        CastSummary {
            room_id: self.room_id.clone(),
            room_name: self.room_name.clone(),
            host_name: self.host_name.clone(),
            players: self.players.clone(),
            in_game: self.in_game(),
            watch: self.watch[..16].to_string(),
            spectators: self.watchers.len() as u8,
            spectators_max: SPECT_PER_ROOM as u8,
            match_age_s: self.started.filter(|_| self.in_game()).map(|t| t.elapsed().as_secs().min(u32::MAX as u64) as u32),
        }
    }

    fn state(&self) -> ServerResponse {
        let launch = match (&self.src_ticket, self.relay_room) {
            (Some(t), Some(rr)) => Some(SpectLaunch { relay_addr: None, ticket: t.encode(), relay_room: rr }),
            _ => None,
        };
        ServerResponse::CastState {
            room_id: self.room_id.clone(),
            cast_token: self.token.clone(),
            in_game: self.in_game(),
            watchers: self.watchers.len() as u8,
            launch,
        }
    }

    fn view(&self, w: &Watcher) -> SpectView {
        let state = if self.in_game() && w.ticket.as_ref().map(|(_, r)| Some(*r) == self.relay_room).unwrap_or(false) {
            "ticket"
        } else if self.in_game() && w.watch != self.watch {
            "unwatchable"
        } else {
            "waiting"
        };
        SpectView {
            room_name: self.room_name.clone(),
            in_game: self.in_game(),
            players: self.players.iter().map(|n| SpectPlayer { name: n.clone(), aid: None }).collect(),
            spectators: self.watchers.len() as u8,
            spectators_max: SPECT_PER_ROOM as u8,
            state: state.to_string(),
            match_age_s: self.started.filter(|_| self.in_game()).map(|t| t.elapsed().as_secs().min(u32::MAX as u64) as u32),
            points: false,
            turbo: None,
            cush: None,
        }
    }

    fn answer(&self, i: usize) -> ServerResponse {
        let w = &self.watchers[i];
        let launch = match (&w.ticket, self.relay_room) {
            (Some((t, rr)), Some(cur)) if *rr == cur => Some(SpectLaunch { relay_addr: None, ticket: t.encode(), relay_room: *rr }),
            _ => None,
        };
        ServerResponse::Spectating { room_id: self.room_id.clone(), spect: w.idx, spect_token: w.token.clone(), view: self.view(w), launch }
    }

    /// The LAN match ended (or a newer one started): the relay room closes, the tickets are void.
    fn end_match(&mut self, tx: Option<&Sender<RelayCmd>>) {
        if let (Some(rr), Some(tx)) = (self.relay_room.take(), tx) {
            let _ = tx.send(RelayCmd::CloseRoom(rr));
        }
        self.src_ticket = None;
        self.started = None;
        for w in self.watchers.iter_mut() {
            w.ticket = None;
        }
    }

    /// A LAN match started: a memberless relay room, the source's ticket, every watcher of this watch its ticket.
    fn start_match(&mut self, tx: Option<&Sender<RelayCmd>>, ttl_us: u64) {
        let Some(tx) = tx else { return };
        let Some(w8) = watch8(&self.watch) else { return };
        let (rtx, rrx) = std::sync::mpsc::channel();
        let _ = tx.send(RelayCmd::OpenRoom { name: self.room_id.clone(), members: Vec::new(), ttl_us, dev: false, hostmig: Some(false), reply: rtx });
        let Ok(rr) = rrx.recv_timeout(Duration::from_secs(2)) else { return };
        let t = Ticket::random();
        let _ = tx.send(RelayCmd::CastSource { room: rr, watch8: w8, host_engine: self.engine, ticket: t.clone() });
        self.relay_room = Some(rr);
        self.src_ticket = Some(t);
        self.started = Some(Instant::now());
        for w in self.watchers.iter_mut() {
            if w.watch == self.watch {
                let t = Ticket::random();
                let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: w.idx, ticket: t.clone() });
                w.ticket = Some((t, rr));
            }
        }
    }
}

fn clean_players(v: &[String]) -> Vec<String> {
    v.iter().take(CAST_PLAYERS_MAX).map(|n| clean_name(n)).filter(|n| !n.is_empty()).collect()
}

fn engine_index(e: &str) -> Option<u8> {
    ENGINES.iter().position(|x| *x == e).map(|i| i as u8)
}

impl Lobby {
    /// The dedicated server takes cast rooms.
    fn cast_enabled(&self) -> bool {
        self.cfg.lan_cast && self.cfg.spectate && self.cfg.mode == crate::proto::wire::mode::DEDICATED
    }

    /// A LAN server takes CastHost (the set store, REJOIN-LAN).
    fn cast_host_enabled(&self) -> bool {
        self.cfg.mode == crate::proto::wire::mode::LAN && self.spect_store()
    }

    // ------------------------------------------------------------ LAN server

    /// CastHost (module doc).
    pub(crate) fn cast_host(&mut self, room_id: &str, slot: u8, tok: &Option<String>, watch: &str, on: bool) -> ServerResponse {
        if !self.cast_host_enabled() {
            return err(ERR_CAST_OFF);
        }
        let Some(room) = self.rooms.get(room_id) else {
            return err("Oda bulunamadi.");
        };
        if !self.check_token(room, slot, tok) {
            self.unauthorized();
            return err("Yetkisiz istek.");
        }
        if room.players.iter().find(|p| p.is_host).map(|p| p.slot) != Some(slot) {
            return err(ERR_CAST_NOT_HOST);
        }
        let tx = self.relay.clone();
        let room = self.rooms.get_mut(room_id).unwrap();
        // a newer CastHost replaces the older registration (and off removes it)
        if let Some(i) = room.spect.specs.iter().position(|s| s.cast) {
            let old = room.spect.specs.remove(i);
            if let (Some((_, rr)), Some(tx)) = (old.ticket.as_ref(), tx.as_ref()) {
                let _ = tx.send(RelayCmd::RemoveSpectator { room: *rr, spect: old.idx });
            }
        }
        if !on {
            if self.evlog.on {
                self.evlog.push(Some(room_id), None, "cast_host", vec![("on", false.into())]);
            }
            return ServerResponse::LeftRoom;
        }
        if !watch_valid(watch) || watch8(watch).is_none() {
            return err(ERR_SPECT_BUILD);
        }
        if room.spect.specs.len() >= SPECT_PER_ROOM {
            return err(ERR_SPECT_FULL);
        }
        let idx = (0..SPECT_PER_ROOM as u8).find(|i| !room.spect.specs.iter().any(|s| s.idx == *i)).unwrap_or(0);
        let mut sp = Spectator {
            idx,
            name: String::new(),
            token: token(),
            watch: watch.to_string(),
            last_poll: Instant::now(),
            ticket: None,
            unwatchable: false,
            bound: false,
            rejoin: None,
            take: false,
            take_aid: None,
            peer: None,
            rtt_ms: None,
            unnamed: false,
            seed: 0,
            seed_state: "",
            cast: true,
        };
        // a match of this watch runs now: the ticket at once (the host turned the cast on mid-match)
        if let (true, Some(rr), Some(mw), Some(tx)) = (room.in_game, room.relay_room, room.spect.match_watch.as_ref(), tx.as_ref()) {
            if *mw == sp.watch {
                let t = Ticket::random();
                let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: idx, ticket: t.clone() });
                sp.ticket = Some((t, rr));
            }
        }
        room.spect.specs.push(sp);
        room.spect.specs.sort_by_key(|s| s.idx);
        let i = room.spect.specs.iter().position(|s| s.idx == idx).unwrap_or(0);
        if self.evlog.on {
            self.evlog.push(Some(room_id), room.relay_room, "cast_host", vec![("on", true.into()), ("spect", idx.into())]);
        }
        room.spect_answer(i)
    }

    // ------------------------------------------------------------ dedicated server

    /// CastOpen (module doc).
    pub(crate) fn cast_open(&mut self, room_name: &str, host_name: &str, players: &[String], watch: &str, engine: &str, peer: IpAddr) -> ServerResponse {
        if !self.cast_enabled() {
            return err(ERR_CAST_OFF);
        }
        let Some(e) = engine_index(engine) else { return err(ERR_CAST_BAD) };
        if !watch_valid(watch) {
            return err(ERR_CAST_BAD);
        }
        if !self.rate_ok(true, peer) {
            self.abuse.create_limited += 1;
            self.evlog.reject(None, None, "cast_rate");
            return err(super::super::ERR_CREATE_RATE);
        }
        if self.rooms.len() + self.casts.len() >= self.cfg.max_rooms {
            self.evlog.reject(None, None, "cast_full");
            return err(ERR_CAST_FULL);
        }
        if self.hide_ip() {
            let (rooms, _) = self.ip_usage(peer);
            if rooms + self.casts.from_ip(peer) >= self.cfg.max_rooms_per_ip {
                self.evlog.reject(None, None, "cast_ip_cap");
                return err(ERR_CAST_FULL);
            }
        }
        let room_id = format!("ODA-{:03}", self.room_seq);
        self.room_seq = self.room_seq.wrapping_add(1);
        let name = clean_text(room_name, self.cfg.room_name_cap);
        let host = clean_name(host_name);
        let r = CastRoom {
            room_id: room_id.clone(),
            room_name: if name.is_empty() { "Yerel oda".to_string() } else { name },
            host_name: if host.is_empty() { "Host".to_string() } else { host },
            players: clean_players(players),
            token: token(),
            peer,
            watch: watch.to_string(),
            engine: e,
            last_poll: Instant::now(),
            match_n: None,
            started: None,
            relay_room: None,
            src_ticket: None,
            watchers: Vec::new(),
        };
        let a = r.state();
        self.casts.rooms.insert(room_id.clone(), r);
        if self.evlog.on {
            self.evlog.push(Some(&room_id), None, "cast_open", vec![]);
        }
        a
    }

    /// The cast room `room_id` when `tok` is its token (a wrong token for a live room is counted as unauthorized).
    fn cast_auth(&mut self, room_id: &str, tok: &str) -> bool {
        let ok = self.casts.rooms.get(room_id).map(|r| ct_eq(tok, &r.token));
        match ok {
            Some(true) => true,
            Some(false) => {
                self.unauthorized();
                false
            }
            None => false,
        }
    }

    /// CastPoll (module doc).
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn cast_poll(
        &mut self,
        room_id: &str,
        tok: &str,
        players: &[String],
        in_game: bool,
        match_n: u32,
        watch: Option<&str>,
        engine: Option<&str>,
    ) -> ServerResponse {
        if !self.cast_enabled() {
            return err(ERR_CAST_OFF);
        }
        if !self.cast_auth(room_id, tok) {
            return err(ERR_CAST_NOT_FOUND);
        }
        let watch = match watch {
            Some(w) if watch_valid(w) => Some(w.to_string()),
            Some(_) => return err(ERR_CAST_BAD),
            None => None,
        };
        let engine = match engine {
            Some(e) => match engine_index(e) {
                Some(i) => Some(i),
                None => return err(ERR_CAST_BAD),
            },
            None => None,
        };
        let tx = self.relay.clone();
        let ttl = self.cfg.ticket_ttl_us;
        let r = self.casts.rooms.get_mut(room_id).unwrap();
        r.last_poll = Instant::now();
        r.players = clean_players(players);
        let changed = watch.as_ref().is_some_and(|w| *w != r.watch) || engine.is_some_and(|e| e != r.engine);
        if let Some(w) = watch {
            r.watch = w;
        }
        if let Some(e) = engine {
            r.engine = e;
        }
        let new_match = in_game && (r.relay_room.is_none() || r.match_n != Some(match_n) || changed);
        if (!in_game || new_match) && r.relay_room.is_some() {
            r.end_match(tx.as_ref());
        }
        if new_match {
            r.match_n = Some(match_n);
            r.start_match(tx.as_ref(), ttl);
        }
        r.state()
    }

    /// CastClose (module doc).
    pub(crate) fn cast_close(&mut self, room_id: &str, tok: &str) -> ServerResponse {
        if !self.cast_enabled() {
            return err(ERR_CAST_OFF);
        }
        if !self.casts.rooms.contains_key(room_id) {
            return ServerResponse::LeftRoom;
        }
        if !self.cast_auth(room_id, tok) {
            return err(ERR_CAST_NOT_FOUND);
        }
        let tx = self.relay.clone();
        if let Some(mut r) = self.casts.rooms.remove(room_id) {
            r.end_match(tx.as_ref());
        }
        ServerResponse::LeftRoom
    }

    /// ListCasts.
    pub(crate) fn list_casts(&self) -> ServerResponse {
        if !self.cast_enabled() {
            return err(ERR_CAST_OFF);
        }
        let mut v: Vec<CastSummary> = self.casts.rooms.values().map(|r| r.summary()).collect();
        v.sort_by(|a, b| a.room_id.cmp(&b.room_id));
        ServerResponse::CastList { rooms: v }
    }

    /// SpectateRoom of a cast room (the caller routed it here).
    pub(crate) fn cast_spectate(&mut self, room_id: &str, player_name: &str, watch: &str, mode_: &str, peer: IpAddr) -> ServerResponse {
        if !self.cast_enabled() || mode_ == "take" {
            return err(super::ERR_SPECT_OFF);
        }
        if !watch_valid(watch) || !(mode_ == "now" || mode_ == "next") {
            return err(super::ERR_SPECT_BAD);
        }
        if !self.rate_ok(false, peer) {
            self.abuse.join_limited += 1;
            return err(super::super::ERR_JOIN_RATE);
        }
        let total = self.rooms.values().map(|r| r.spect.count()).sum::<usize>() + self.casts.watchers();
        let tx = self.relay.clone();
        let r = self.casts.rooms.get_mut(room_id).unwrap();
        if watch != r.watch {
            return err(ERR_SPECT_BUILD);
        }
        if r.watchers.len() >= SPECT_PER_ROOM {
            return err(ERR_SPECT_FULL);
        }
        if total >= SPECT_PER_SERVER {
            return err(ERR_SPECT_SERVER_FULL);
        }
        let idx = (0..SPECT_PER_ROOM as u8).find(|i| !r.watchers.iter().any(|w| w.idx == *i)).unwrap_or(0);
        let name = clean_name(player_name);
        let mut w = Watcher {
            idx,
            name: if name.is_empty() { format!("Izleyici{}", idx + 1) } else { name },
            token: token(),
            watch: watch.to_string(),
            last_poll: Instant::now(),
            ticket: None,
        };
        if let (true, Some(rr), Some(tx)) = (mode_ == "now", r.relay_room, tx.as_ref()) {
            let t = Ticket::random();
            let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: idx, ticket: t.clone() });
            w.ticket = Some((t, rr));
        }
        r.watchers.push(w);
        r.watchers.sort_by_key(|w| w.idx);
        let i = r.watchers.iter().position(|w| w.idx == idx).unwrap_or(0);
        if self.evlog.on {
            let rr = r.relay_room;
            self.evlog.push(Some(room_id), rr, "cast_watch", vec![("spect", idx.into())]);
        }
        let r = self.casts.rooms.get(room_id).unwrap();
        r.answer(i)
    }

    fn cast_find(&self, room_id: &str, spect: u8, tok: &str) -> Option<usize> {
        let r = self.casts.rooms.get(room_id)?;
        let i = r.watchers.iter().position(|w| w.idx == spect)?;
        ct_eq(tok, &r.watchers[i].token).then_some(i)
    }

    /// PollSpectate of a cast room's watcher.
    pub(crate) fn cast_poll_spectate(&mut self, room_id: &str, spect: u8, tok: &str) -> ServerResponse {
        if !self.cast_enabled() {
            return err(super::ERR_SPECT_OFF);
        }
        let Some(i) = self.cast_find(room_id, spect, tok) else {
            if self.casts.rooms.get(room_id).map_or(false, |r| r.watchers.iter().any(|w| w.idx == spect)) {
                self.unauthorized();
            }
            return err(ERR_SPECT_NOT_FOUND);
        };
        let r = self.casts.rooms.get_mut(room_id).unwrap();
        r.watchers[i].last_poll = Instant::now();
        r.answer(i)
    }

    /// LeaveSpectate of a cast room's watcher.
    pub(crate) fn cast_leave_spectate(&mut self, room_id: &str, spect: u8, tok: &str) -> ServerResponse {
        if !self.casts.rooms.get(room_id).map_or(false, |r| r.watchers.iter().any(|w| w.idx == spect)) {
            return ServerResponse::LeftRoom;
        }
        let Some(i) = self.cast_find(room_id, spect, tok) else {
            self.unauthorized();
            return err(ERR_SPECT_NOT_FOUND);
        };
        let tx = self.relay.clone();
        let r = self.casts.rooms.get_mut(room_id).unwrap();
        let w = r.watchers.remove(i);
        if let (Some((_, rr)), Some(tx)) = (w.ticket.as_ref(), tx.as_ref()) {
            let _ = tx.send(RelayCmd::RemoveSpectator { room: *rr, spect: w.idx });
        }
        ServerResponse::LeftRoom
    }

    /// Housekeeping (from `prune`): silent cast rooms close, silent watchers go.
    pub(crate) fn cast_prune(&mut self) {
        if self.casts.rooms.is_empty() {
            return;
        }
        let now = Instant::now();
        let tx = self.relay.clone();
        let dead: Vec<String> =
            self.casts.rooms.values().filter(|r| now.saturating_duration_since(r.last_poll) >= CAST_POLL_TIMEOUT).map(|r| r.room_id.clone()).collect();
        for id in dead {
            if let Some(mut r) = self.casts.rooms.remove(&id) {
                r.end_match(tx.as_ref());
                if self.evlog.on {
                    self.evlog.push(Some(&id), None, "cast_close", vec![("why", "timeout".into())]);
                }
            }
        }
        for r in self.casts.rooms.values_mut() {
            r.watchers.retain(|w| {
                let alive = now.saturating_duration_since(w.last_poll) < SPECT_POLL_TIMEOUT;
                if !alive {
                    if let (Some((_, rr)), Some(tx)) = (w.ticket.as_ref(), tx.as_ref()) {
                        let _ = tx.send(RelayCmd::RemoveSpectator { room: *rr, spect: w.idx });
                    }
                }
                alive
            });
        }
    }

    /// The cast fields of a response (module doc): `cast_rooms` in the dedicated server's RoomList, `cast_ok` / `cast` in a
    /// LAN room's state (the `CAST_*` code of an error comes with the spectators' codes, `spect_code`).
    pub(crate) fn extend_cast(&self, x: &mut ServerResponseExt) {
        match x {
            ServerResponseExt::RoomList { cast_rooms, .. } => {
                if self.cast_enabled() {
                    *cast_rooms = Some(self.casts.len() as u32);
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => {
                if !self.cast_host_enabled() {
                    return;
                }
                let Some(lr) = self.rooms.get(&room.room_id) else { return };
                room.cast_ok = Some(true);
                if lr.spect.specs.iter().any(|s| s.cast) {
                    room.cast = Some(true);
                }
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lobby::{LobbyConfig, RequestExt};
    use crate::proto::wire::mode;
    use std::sync::{Arc, Mutex};

    const W: &str = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";
    const W2: &str = "c12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

    fn ip(k: u8) -> IpAddr {
        format!("192.168.1.{}", 20 + k).parse().unwrap()
    }

    fn lobby(m: u8, on: bool) -> (Lobby, Arc<Mutex<Vec<String>>>) {
        let mut cfg = LobbyConfig::new(m, "192.168.1.5".into());
        cfg.spectate = true;
        cfg.rejoin = true;
        cfg.lan_cast = on;
        cfg.join_burst = 0.0;
        cfg.create_burst = 0.0;
        let log = Arc::new(Mutex::new(Vec::new()));
        let l2 = log.clone();
        let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
        std::thread::spawn(move || {
            let mut next = 7u32;
            for c in rx {
                let s = match c {
                    RelayCmd::OpenRoom { reply, members, .. } => {
                        let _ = reply.send(next);
                        next += 1;
                        format!("open {}", members.len())
                    }
                    RelayCmd::CloseRoom(r) => format!("close {}", r),
                    RelayCmd::SetSpect { .. } => "setspect".to_string(),
                    RelayCmd::CastSource { room, host_engine, watch8, .. } => format!("cast {} {} {}", room, host_engine, crate::util::hex(&watch8)),
                    RelayCmd::AddSpectator { room, spect, .. } => format!("add {} {}", room, spect),
                    RelayCmd::RemoveSpectator { room, spect } => format!("remove {} {}", room, spect),
                    _ => "other".to_string(),
                };
                l2.lock().unwrap().push(s);
            }
        });
        (Lobby::new(cfg, Some(tx)), log)
    }

    fn drain(log: &Arc<Mutex<Vec<String>>>) -> Vec<String> {
        // the relay stand-in runs on its own thread: the lobby sent everything before it answered
        std::thread::sleep(Duration::from_millis(30));
        std::mem::take(&mut *log.lock().unwrap())
    }

    fn code(x: &ServerResponseExt) -> Option<&str> {
        match x {
            ServerResponseExt::Error { code, .. } => code.as_deref(),
            _ => None,
        }
    }

    fn ask(l: &mut Lobby, r: ClientRequest, k: u8) -> ServerResponseExt {
        let r = l.handle_ext(r, RequestExt { watch: Some(W.into()), engine: Some("jit-a64".into()), ..Default::default() }, ip(k));
        l.extend(r)
    }

    /// LAN server: only the room's owner turns the cast on; the room's state then says so to every member (`cast`); the cast
    /// registration is no spectator (count 0) and gets its ticket at StartGame; off takes it away.
    #[test]
    fn lan_cast_host_owner_only_badge_and_ticket() {
        let (mut l, log) = lobby(mode::LAN, false);
        let (room, tok) = match ask(&mut l, ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None }, 0) {
            ServerResponseExt::JoinedRoom { room, player_token, .. } => {
                assert_eq!(room.cast_ok, Some(true));
                assert_eq!(room.cast, None);
                (room.room_id, player_token.unwrap())
            }
            o => panic!("{:?}", o),
        };
        let tok1 = match ask(&mut l, ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None }, 1) {
            ServerResponseExt::JoinedRoom { player_token, .. } => player_token.unwrap(),
            o => panic!("{:?}", o),
        };
        let cast = |slot: u8, t: &str, on: bool| ClientRequest::CastHost { room_id: room.clone(), slot, player_token: Some(t.into()), watch: W.into(), on };
        assert_eq!(code(&ask(&mut l, cast(1, &tok1, true), 1)), Some(CAST_NOT_HOST));
        assert!(matches!(ask(&mut l, cast(1, &tok, true), 1), ServerResponseExt::Error { .. }), "a wrong token");
        let (idx, stok) = match ask(&mut l, cast(0, &tok, true), 0) {
            ServerResponseExt::Spectating { spect, spect_token, view, launch, .. } => {
                assert_eq!(view.spectators, 0);
                assert!(launch.is_none());
                (spect, spect_token)
            }
            o => panic!("{:?}", o),
        };
        match ask(&mut l, ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(tok1.clone()) }, 1) {
            ServerResponseExt::RoomState { room, .. } => {
                assert_eq!(room.cast, Some(true), "every member sees the badge");
                assert_eq!(room.spectator_count, None);
            }
            o => panic!("{:?}", o),
        }
        drain(&log);
        let r = ask(&mut l, ClientRequest::StartGame { room_id: room.clone(), slot: 0, player_token: Some(tok.clone()) }, 0);
        assert!(matches!(r, ServerResponseExt::RoomState { .. }), "{:?}", r);
        let got = drain(&log);
        assert!(got.contains(&format!("add 7 {}", idx)), "{:?}", got);
        match ask(&mut l, ClientRequest::PollSpectate { room_id: room.clone(), spect: idx, spect_token: stok.clone() }, 0) {
            ServerResponseExt::Spectating { launch: Some(la), view, .. } => {
                assert_eq!(la.relay_room, 7);
                assert_eq!(view.state, "ticket");
            }
            o => panic!("{:?}", o),
        }
        assert!(matches!(ask(&mut l, cast(0, &tok, false), 0), ServerResponseExt::LeftRoom));
        assert!(drain(&log).contains(&format!("remove 7 {}", idx)));
        match ask(&mut l, ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(tok1) }, 1) {
            ServerResponseExt::RoomState { room, .. } => assert_eq!(room.cast, None),
            o => panic!("{:?}", o),
        }
        assert_eq!(code(&ask(&mut l, ClientRequest::PollSpectate { room_id: room, spect: idx, spect_token: stok }, 0)), Some(SPECT_NOT_FOUND));
    }

    /// A LAN server without the set store, and a dedicated server, refuse CastHost; a dedicated server without --lan-cast
    /// refuses the cast rooms and writes no `cast_rooms`.
    #[test]
    fn off_where_it_does_not_apply() {
        let (mut l, _log) = lobby(mode::LAN, false);
        l.cfg.rejoin = false;
        let r = ask(&mut l, ClientRequest::CastHost { room_id: "ODA-001".into(), slot: 0, player_token: None, watch: W.into(), on: true }, 0);
        assert_eq!(code(&r), Some(CAST_OFF));
        let r = ask(&mut l, ClientRequest::CastOpen { room_name: "x".into(), host_name: "y".into(), players: vec![], watch: W.into(), engine: "jit-a64".into() }, 0);
        assert_eq!(code(&r), Some(CAST_OFF));
        let (mut d, _log) = lobby(mode::DEDICATED, false);
        let r = ask(&mut d, ClientRequest::CastOpen { room_name: "x".into(), host_name: "y".into(), players: vec![], watch: W.into(), engine: "jit-a64".into() }, 0);
        assert_eq!(code(&r), Some(CAST_OFF));
        assert_eq!(code(&ask(&mut d, ClientRequest::ListCasts, 0)), Some(CAST_OFF));
        match ask(&mut d, ClientRequest::ListRooms, 0) {
            ServerResponseExt::RoomList { cast_rooms, .. } => assert_eq!(cast_rooms, None),
            o => panic!("{:?}", o),
        }
        let j = serde_json::to_string(&ask(&mut d, ClientRequest::ListRooms, 0)).unwrap();
        assert!(!j.contains("cast"), "{}", j);
    }

    /// Dedicated: the cast room is listed (watch only), its watchers follow the LAN matches (one memberless relay room per
    /// match, the source's ticket in CastState), the caps hold, a wrong token is refused, CastClose ends it.
    #[test]
    fn dedicated_cast_room_follows_the_lan_matches() {
        let (mut l, log) = lobby(mode::DEDICATED, true);
        let open = |players: Vec<String>, engine: &str| ClientRequest::CastOpen {
            room_name: "Ev odasi".into(),
            host_name: "Ali\n".into(),
            players,
            watch: W.into(),
            engine: engine.into(),
        };
        assert_eq!(code(&ask(&mut l, open(vec![], "z80"), 0)), Some(CAST_BAD));
        let (rid, ct) = match ask(&mut l, open(vec!["Ali".into(), "Veli".into()], "jit-a64"), 0) {
            ServerResponseExt::CastState { room_id, cast_token, in_game, watchers, launch } => {
                assert!(!in_game && watchers == 0 && launch.is_none());
                (room_id, cast_token)
            }
            o => panic!("{:?}", o),
        };
        match ask(&mut l, ClientRequest::ListRooms, 1) {
            ServerResponseExt::RoomList { rooms, cast_rooms, .. } => {
                assert!(rooms.is_empty(), "a cast room is not a joinable room");
                assert_eq!(cast_rooms, Some(1));
            }
            o => panic!("{:?}", o),
        }
        match ask(&mut l, ClientRequest::ListCasts, 1) {
            ServerResponseExt::CastList { rooms } => {
                assert_eq!(rooms.len(), 1);
                assert_eq!(rooms[0].host_name, "Ali");
                assert_eq!(rooms[0].players, vec!["Ali".to_string(), "Veli".to_string()]);
                assert_eq!(rooms[0].watch, &W[..16]);
                assert!(!rooms[0].in_game);
            }
            o => panic!("{:?}", o),
        }
        // joining, taking a seat or the wrong build: refused
        let r = ask(&mut l, ClientRequest::JoinRoom { room_id: rid.clone(), player_name: "X".into(), client_ip_override: None, client_build: None, net_proto: None }, 1);
        assert!(matches!(r, ServerResponseExt::Error { .. }), "{:?}", r);
        let spect = |name: &str, w: &str, m: &str| ClientRequest::SpectateRoom {
            room_id: rid.clone(),
            player_name: name.into(),
            client_build: None,
            net_proto: None,
            watch: w.into(),
            mode: m.into(),
        };
        assert_eq!(code(&ask(&mut l, spect("X", W, "take"), 1)), Some(SPECT_OFF));
        assert_eq!(code(&ask(&mut l, spect("X", W2, "next"), 1)), Some(SPECT_BUILD));
        let (s0, t0) = match ask(&mut l, spect("Izleyen", W, "next"), 1) {
            ServerResponseExt::Spectating { spect, spect_token, view, launch, .. } => {
                assert_eq!(view.state, "waiting");
                assert!(launch.is_none());
                (spect, spect_token)
            }
            o => panic!("{:?}", o),
        };
        drain(&log);
        // the LAN match starts
        let poll = |ig: bool, n: u32, t: &str| ClientRequest::CastPoll {
            room_id: rid.clone(),
            cast_token: t.into(),
            players: vec!["Ali".into(), "Veli".into(), "Can".into()],
            in_game: ig,
            match_n: n,
            watch: None,
            engine: None,
        };
        assert_eq!(code(&ask(&mut l, poll(true, 1, "bad"), 0)), Some(CAST_NOT_FOUND));
        let rr = match ask(&mut l, poll(true, 1, &ct), 0) {
            ServerResponseExt::CastState { in_game: true, watchers: 1, launch: Some(la), .. } => la.relay_room,
            o => panic!("{:?}", o),
        };
        let got = drain(&log);
        assert_eq!(got, vec!["open 0".to_string(), format!("cast {} 0 {}", rr, &W[..16]), format!("add {} {}", rr, s0)]);
        match ask(&mut l, ClientRequest::PollSpectate { room_id: rid.clone(), spect: s0, spect_token: t0.clone() }, 1) {
            ServerResponseExt::Spectating { launch: Some(la), view, .. } => {
                assert_eq!(la.relay_room, rr);
                assert_eq!(view.state, "ticket");
                assert_eq!(view.players.len(), 3);
            }
            o => panic!("{:?}", o),
        }
        // the same match: nothing new; a newer one: a new relay room
        assert!(matches!(ask(&mut l, poll(true, 1, &ct), 0), ServerResponseExt::CastState { .. }));
        assert!(drain(&log).is_empty());
        assert!(matches!(ask(&mut l, poll(true, 2, &ct), 0), ServerResponseExt::CastState { .. }));
        let got = drain(&log);
        assert_eq!(got[0], format!("close {}", rr));
        assert_eq!(got[1], "open 0");
        // a watcher "now" during a match gets its ticket at once
        match ask(&mut l, spect("Ikinci", W, "now"), 2) {
            ServerResponseExt::Spectating { launch: Some(_), .. } => {}
            o => panic!("{:?}", o),
        }
        // the match ends: the relay room closes, the watchers wait
        match ask(&mut l, poll(false, 2, &ct), 0) {
            ServerResponseExt::CastState { in_game: false, launch: None, watchers: 2, .. } => {}
            o => panic!("{:?}", o),
        }
        assert!(drain(&log).iter().any(|s| s.starts_with("close ")));
        // cap: 8 watchers per cast room
        for k in 0..6 {
            assert!(matches!(ask(&mut l, spect("W", W, "next"), 3), ServerResponseExt::Spectating { .. }), "watcher {}", k);
        }
        assert_eq!(code(&ask(&mut l, spect("W", W, "next"), 3)), Some(SPECT_FULL));
        assert!(matches!(ask(&mut l, ClientRequest::LeaveSpectate { room_id: rid.clone(), spect: s0, spect_token: t0 }, 1), ServerResponseExt::LeftRoom));
        // the host stops the cast: the room goes
        assert_eq!(code(&ask(&mut l, ClientRequest::CastClose { room_id: rid.clone(), cast_token: "bad".into() }, 0)), Some(CAST_NOT_FOUND));
        assert!(matches!(ask(&mut l, ClientRequest::CastClose { room_id: rid.clone(), cast_token: ct }, 0), ServerResponseExt::LeftRoom));
        match ask(&mut l, ClientRequest::ListCasts, 1) {
            ServerResponseExt::CastList { rooms } => assert!(rooms.is_empty()),
            o => panic!("{:?}", o),
        }
    }

    /// Cast rooms count against the room limits: the server's and the source address's.
    #[test]
    fn cast_rooms_count_against_the_room_limits() {
        let (mut l, _log) = lobby(mode::DEDICATED, true);
        l.cfg.max_rooms_per_ip = 2;
        l.cfg.max_rooms = 3;
        let open = || ClientRequest::CastOpen { room_name: "o".into(), host_name: "h".into(), players: vec![], watch: W.into(), engine: "interp".into() };
        assert!(matches!(ask(&mut l, open(), 0), ServerResponseExt::CastState { .. }));
        assert!(matches!(ask(&mut l, open(), 0), ServerResponseExt::CastState { .. }));
        assert_eq!(code(&ask(&mut l, open(), 0)), Some(CAST_FULL), "per address");
        assert!(matches!(ask(&mut l, open(), 1), ServerResponseExt::CastState { .. }));
        assert_eq!(code(&ask(&mut l, open(), 2)), Some(CAST_FULL), "per server");
        let r = ask(&mut l, ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None }, 4);
        assert!(matches!(r, ServerResponseExt::Error { .. }), "the server's room limit counts the cast rooms: {:?}", r);
    }
}
