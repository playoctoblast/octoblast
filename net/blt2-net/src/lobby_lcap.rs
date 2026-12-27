//! v3.1 LCAP + B10, lobby side (`crate::lcap` has the rules; PLAN §8.1
//! rulings 92, 93, 101). A child module of `lobby` (its hooks there stay one
//! line each).
//!
//! - **The ceiling.** A `CreateRoom` with `l_max` (3.1 apps always send their
//!   stepper value) makes the room an LCAP room: its pick is kept
//!   (`lcap::clamp_pick`), the owner may change it with `SetRoomOptions`
//!   until the match starts, and at StartGame the relay room gets
//!   `lcap::room_ceiling` (never above the server's own `--l-max`,
//!   `LobbyConfig::l_max_bound`) with `RelayCmd::SetRoomLMax`, sent only when
//!   it is below the bound (the relay's own policy covers the rest, so a room
//!   without a pick on a server at its default bound sees no new command).
//!   A room created without `l_max` (an app before 3.1) gets 83 ms
//!   (`lcap::CEIL_DEFAULT`) when the server allows more.
//! - **The responses** of an LCAP room carry `RoomSummaryExt.l_max` and
//!   `RoomDetailExt.lcap`: the ceiling, the bound, the live recommendation
//!   (`lcap::live_l` over the present real members: the relay's session
//!   history of the room, else the ping the app reports with `PollRoom`)
//!   and the last match's summary (`RelayEvent::MatchLcap`, names filled in
//!   from the seats). Other rooms are byte-identical to the lobby before 3.1.
//! - Behind `LobbyConfig::lcap` (blt2-server `--lcap on|off`, default on):
//!   off ignores `l_max` and `ping_ms` and refuses `SetRoomOptions`.
//! - **3.6 C-PAY-ODA** (owner 7 Dec 2026): the room's "Yetişme payı" rides on the same room: `CreateRoom.cush` /
//!   `SetRoomOptions.cush` (0 | 1 | 2 | 4, or `CUSH_PLAYER` = "Oyuncu") set it, `RoomLcap.cush` carries it (absent =
//!   "Oyuncu", the default, so such a room is byte-identical to before). Pacing only: the server never acts on it, the
//!   apps use it as their cushion maximum in the room.
//! - **3.6 TURBO-BOMBA** (owner 3 Dec 2026): the room's turbo bomb key rides on the same room: `CreateRoom.turbo` /
//!   `SetRoomOptions.turbo` (0 = off, 1..=4 = on) set it, `RoomLcap.turbo` carries it (absent = off, the default, so
//!   such a room is byte-identical to before). Input only: the server never acts on it, the apps let their turbo key
//!   act only in a room that has it on.

use std::net::IpAddr;

use super::{err, Lobby, LobbyRoom};
use crate::lcap::{self, LiveMember};
use crate::proto::lobby::*;
use crate::relay::RelayEvent;

/// The refusals of `SetRoomOptions` (user-facing, ASCII Turkish as the
/// lobby's other lines).
pub const ERR_LCAP_OFF: &str = "Bu sunucu gecikme tavani secimini desteklemiyor.";
pub const ERR_LCAP_NOT_HOST: &str = "Gecikme tavanini yalnizca oda sahibi degistirebilir.";
pub const ERR_LCAP_IN_GAME: &str = "Mac suruyor: tavan mac bitince degistirilebilir.";
/// A reported ping above this is kept as this (ms).
pub const PING_CAP_MS: u32 = 2_000;

/// C-PAY-ODA: a requested `cush` as the room keeps it: None = no valid value (unchanged), Some(None) = "Oyuncu",
/// Some(Some(n)) = the number n (0 | 1 | 2 | 4).
fn room_cush(req: Option<u32>) -> Option<Option<u32>> {
    cush_choice(req).map(|c| (c != CUSH_PLAYER).then_some(c))
}

/// TURBO-BOMBA: a requested `turbo` as the room keeps it: None = no valid value (unchanged), Some(None) = off,
/// Some(Some(n)) = on with n frames (1..=4).
fn room_turbo(req: Option<u32>) -> Option<Option<u32>> {
    turbo_choice(req).map(|t| (t != 0).then_some(t))
}

impl LobbyRoom {
    /// The ceiling the room's relay room gets.
    pub(super) fn lcap_ceiling(&self, bound: u32) -> u32 {
        lcap::room_ceiling(self.lcap, bound)
    }

    /// The live recommendation over the present real members.
    fn lcap_live(&self) -> Option<(u32, u8)> {
        let mut v = Vec::new();
        for p in &self.players {
            if self.party.is_virtual(p.slot) {
                continue; // a local player shares its owner's link
            }
            if let Some(r) = self.sess_rtt.get(&p.slot) {
                v.push(LiveMember {
                    slot: p.slot,
                    p50_ms: r.p50_ms as f64,
                    q_ms: Some(r.q_ms as f64),
                    hist_s: r.hist_s as f64,
                    match_s: r.match_s as f64,
                });
            } else if let Some(ms) = self.pings.get(&p.slot) {
                v.push(LiveMember { slot: p.slot, p50_ms: *ms as f64, q_ms: None, hist_s: 0.0, match_s: 0.0 });
            }
        }
        lcap::live_l(&v)
    }

    /// A seat changed hands (join, leave): its round trips go.
    pub(super) fn lcap_forget(&mut self, slot: u8) {
        self.pings.remove(&slot);
        self.sess_rtt.remove(&slot);
    }
}

impl Lobby {
    /// CreateRoom: `l_max` makes the room an LCAP room.
    pub(super) fn lcap_create(&self, room: &mut LobbyRoom, ext: &RequestExt) {
        if self.cfg.lcap {
            room.lcap = ext.l_max.map(lcap::clamp_pick);
            room.cush = room_cush(ext.cush).flatten();
            room.turbo = room_turbo(ext.turbo).flatten(); // TURBO-BOMBA
        }
    }

    /// PollRoom: the app's own round trip.
    pub(super) fn lcap_poll(&mut self, room_id: &str, slot: u8, ext: &RequestExt) {
        if !self.cfg.lcap {
            return;
        }
        let Some(ms) = ext.ping_ms else {
            return;
        };
        if let Some(room) = self.rooms.get_mut(room_id).filter(|r| r.lcap.is_some()) {
            if room.players.iter().any(|p| p.slot == slot) {
                room.pings.insert(slot, ms.min(PING_CAP_MS));
            }
        }
    }

    /// `RelayEvent::MatchLcap`: keep the summary (names from the seats) and
    /// the members' round trips.
    pub(super) fn lcap_event(&mut self, ev: &RelayEvent) {
        let RelayEvent::MatchLcap { room: rr, sum, rtt } = ev else {
            return;
        };
        let on = self.cfg.lcap;
        for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(*rr)) {
            let mut s = sum.clone();
            s.names = s
                .slots
                .iter()
                .map(|slot| room.players.iter().find(|p| p.slot == *slot).map_or_else(|| format!("Slot{}", slot), |p| p.name.clone()))
                .collect();
            if self.evlog.on && on {
                let f = vec![
                    ("slow_pct", s.slow_pct.into()),
                    ("cause", s.cause.clone().into()),
                    ("slots", s.slots.clone().into()),
                    ("rec_l", s.rec_l.into()),
                    ("wanted_l", s.wanted_l.into()),
                    ("l_used", s.l_used.into()),
                    ("l_max", s.l_max.into()),
                ];
                self.evlog.push(Some(&room.room_id), Some(*rr), "match_lcap", f);
            }
            room.lcap_last = Some(s);
            for r in rtt {
                room.sess_rtt.insert(r.slot, r.clone());
            }
        }
    }

    /// SetRoomOptions: the owner's new ceiling, outside a match.
    pub(super) fn set_room_options(
        &mut self,
        room_id: &str,
        slot: u8,
        tok: &Option<String>,
        l_max: Option<u32>,
        cush: Option<u32>,
        turbo: Option<u32>,
        _peer_ip: IpAddr,
    ) -> ServerResponse {
        if !self.cfg.lcap {
            return err(ERR_LCAP_OFF);
        }
        let not_host = std::cell::Cell::new(false);
        let nh = &not_host;
        let resp = self.slot_op(room_id, slot, tok, move |room, slot, _| {
            if room.lcap.is_none() {
                return Some(err(ERR_LCAP_OFF));
            }
            if !room.players.iter().any(|p| p.slot == slot && p.is_host) {
                nh.set(true);
                return Some(err(ERR_LCAP_NOT_HOST));
            }
            if room.in_game {
                return Some(err(ERR_LCAP_IN_GAME));
            }
            if let Some(l) = l_max {
                room.lcap = Some(lcap::clamp_pick(l));
            }
            if let Some(c) = room_cush(cush) {
                room.cush = c; // C-PAY-ODA
            }
            if let Some(t) = room_turbo(turbo) {
                room.turbo = t; // TURBO-BOMBA
            }
            None
        });
        if not_host.get() {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            self.evlog.reject(Some(room_id), rr, "not_host");
        }
        resp
    }

    /// The LCAP fields of a response (module doc); nothing for other rooms.
    pub(super) fn extend_lcap(&self, x: &mut ServerResponseExt) {
        if !self.cfg.lcap {
            return;
        }
        let bound = self.cfg.l_max_bound;
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    if let Some(r) = self.rooms.get(&s.s.room_id).filter(|r| r.lcap.is_some()) {
                        s.l_max = Some(r.lcap_ceiling(bound));
                    }
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => {
                let Some(r) = self.rooms.get(&room.room_id).filter(|r| r.lcap.is_some()) else {
                    return;
                };
                let live = r.lcap_live();
                room.lcap = Some(RoomLcap {
                    l_max: r.lcap_ceiling(bound),
                    bound,
                    live_l: live.map(|x| x.0),
                    live_slot: live.map(|x| x.1),
                    last: r.lcap_last.clone(),
                    cush: r.cush,
                    turbo: r.turbo,
                });
            }
            _ => {}
        }
    }
}
