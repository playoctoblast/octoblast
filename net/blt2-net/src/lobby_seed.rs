//! 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`; design `docs/v36/E-DURUM-TASARIM.md` §6 row 2): the lobby side of the
//! round-start state transfer. A child module of `lobby_spect` (it marks spectator registrations); its hooks in `lobby.rs`
//! are the three new requests and one line each after SpectateRoom / RejoinRoom.
//!
//! - **SeedHost** (the running match's parent, with its seat token and the match's watch identity): a spectator
//!   registration with the seed role HOST (`RelayCmd::SeedRole`); its ticket's session uploads the containers. It is not a
//!   spectator anywhere the room shows them (counts, lists), and goes with the match. A newer SeedHost replaces it.
//! - **A newcomer asks** with `SpectateRoom mode "take"` and `seed: true` (BOT-1's ticket, GEC-1's seat choice): only
//!   while the parent's uploader is registered (else `SEED_NO_HOST`, nothing registered). It waits as "asked" until the
//!   parent answers (**JoinAnswer** accept true/false; ruling 287 item 2: only a new player is asked).
//! - **A returning player** (`RejoinRoom` with `seed: true`) gets the state without a question (role OWN, "granted").
//! - **DURUM-YOLLAR: a spectator** (`SpectateRoom` mode "now" with `seed: true`) watches from the next round: role WATCH,
//!   granted without a question; it takes no seat, so it is not in SeedPoll (the host's OK never waits for it).
//! - **SeedPoll** gives the parent the list (`SeedState.joins`: index, name, state, `ret`); the relay's states arrive as
//!   `RelayEvent::SpectState` "seed_*" (`spect_event`).
//!
//! With `LobbyConfig::seed` off: the three requests answer `SEED_OFF`, the `seed` field is ignored, nothing else changes.

use std::net::IpAddr;
use std::time::Instant;

use super::super::{err, token, Lobby};
use super::{watch8, Spectator, ERR_SPECT_BUILD, ERR_SPECT_FULL};
use crate::proto::crypto::Ticket;
use crate::proto::lobby::{watch_valid, JoinAsk, ServerResponse};
use crate::seed_wire::seed_role;
use crate::server::RelayCmd;
use crate::spect_wire::SPECT_PER_ROOM;

/// Refusals (ASCII Turkish like the lobby's other lines; an app shows its own text by the code).
pub const ERR_SEED_OFF: &str = "Bu sunucuda durum aktarimi yok.";
pub const ERR_SEED_NOT_PARENT: &str = "Durum aktarimini yalniz macin kurucusu yapar.";
pub const ERR_SEED_NO_HOST: &str = "Bu macta durum aktarilmiyor.";
pub const ERR_SEED_NOT_ASKED: &str = "Cevap bekleyen oyuncu yok.";

/// The relay's "seed_<x>" state as the lobby's word (`JoinAsk.state`).
pub fn state_word(x: &str) -> &'static str {
    match x {
        "granted" => "granted",
        "sent" => "sent",
        "ready" => "ready",
        "done" => "done",
        "missed" => "missed",
        "failed" => "failed",
        "refused" => "refused",
        _ => "cancel",
    }
}

impl Lobby {
    /// The match parent of `room_id` may act with (slot, token): Ok(relay room), else the refusal.
    fn seed_parent(&mut self, room_id: &str, slot: u8, tok: &Option<String>) -> Result<u32, ServerResponse> {
        if !self.cfg.seed || !self.cfg.rejoin || !self.spect_store() {
            return Err(err(ERR_SEED_OFF));
        }
        let Some(room) = self.rooms.get(room_id) else {
            return Err(err("Oda bulunamadi."));
        };
        if !self.check_token(room, slot, tok) {
            self.evlog.reject(Some(room_id), room.relay_room, "unauthorized");
            self.unauthorized();
            return Err(err("Yetkisiz istek."));
        }
        let parent = room.match_parent.or_else(|| room.players.iter().find(|p| p.is_host).map(|p| p.slot));
        match (room.in_game, room.relay_room, parent == Some(slot), room.hostmig && room.match_host_statue) {
            (true, Some(rr), true, false) => Ok(rr),
            _ => Err(err(ERR_SEED_NOT_PARENT)),
        }
    }

    /// SeedHost (module doc).
    pub(crate) fn seed_host(&mut self, room_id: &str, slot: u8, tok: &Option<String>, watch: &str, _peer_ip: IpAddr) -> ServerResponse {
        let rr = match self.seed_parent(room_id, slot, tok) {
            Ok(rr) => rr,
            Err(e) => return e,
        };
        if !watch_valid(watch) || watch8(watch).is_none() {
            return err(ERR_SPECT_BUILD);
        }
        // G-SUNUCU-NOKTA: the server keeps round points: the uploader may send its replay points
        // (3.7 Y-LANESIT: also a LAN server that records with points, `LobbyConfig::replay_points`)
        let points = self.cfg.replay_points || self.cfg.replays.as_ref().is_some_and(|s| s.cfg.points);
        let room = self.rooms.get_mut(room_id).unwrap();
        if room.spect.match_watch.as_deref() != Some(watch) {
            return err(ERR_SPECT_BUILD);
        }
        // a newer SeedHost replaces the older one
        if let Some(i) = room.spect.specs.iter().position(|s| s.seed == seed_role::HOST) {
            let old = room.spect.specs.remove(i);
            if let (Some((_, r)), Some(tx)) = (old.ticket.as_ref(), self.relay.as_ref()) {
                let _ = tx.send(RelayCmd::RemoveSpectator { room: *r, spect: old.idx });
            }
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
            seed: seed_role::HOST,
            seed_state: "",
            cast: false,
        };
        if let Some(tx) = self.relay.as_ref() {
            let t = Ticket::random();
            let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: idx, ticket: t.clone() });
            let _ = tx.send(RelayCmd::SeedRole { room: rr, spect: idx, role: seed_role::HOST });
            sp.ticket = Some((t, rr));
        }
        room.spect.specs.push(sp);
        room.spect.specs.sort_by_key(|s| s.idx);
        let i = room.spect.specs.iter().position(|s| s.idx == idx).unwrap_or(0);
        if self.evlog.on {
            self.evlog.push(Some(room_id), Some(rr), "seed_host", vec![("slot", slot.into()), ("spect", idx.into())]);
        }
        let mut a = room.spect_answer(i);
        if let ServerResponse::Spectating { view, .. } = &mut a {
            view.points = points;
        }
        a
    }

    /// The newcomers that asked for the state (SeedState).
    fn seed_state(&self, room_id: &str) -> ServerResponse {
        let joins = self
            .rooms
            .get(room_id)
            .map(|r| {
                r.spect
                    .specs
                    .iter()
                    .filter(|s| s.seed == seed_role::ASKED || s.seed == seed_role::OWN)
                    .map(|s| JoinAsk { spect: s.idx, name: s.name.clone(), state: s.seed_state.to_string(), ret: s.seed == seed_role::OWN })
                    .collect()
            })
            .unwrap_or_default();
        ServerResponse::SeedState { room_id: room_id.to_string(), joins }
    }

    /// SeedPoll (module doc).
    pub(crate) fn seed_poll(&mut self, room_id: &str, slot: u8, tok: &Option<String>) -> ServerResponse {
        if let Err(e) = self.seed_parent(room_id, slot, tok) {
            return e;
        }
        self.seed_state(room_id)
    }

    /// JoinAnswer (module doc).
    pub(crate) fn join_answer(&mut self, room_id: &str, slot: u8, tok: &Option<String>, spect: u8, accept: bool) -> ServerResponse {
        let rr = match self.seed_parent(room_id, slot, tok) {
            Ok(rr) => rr,
            Err(e) => return e,
        };
        let room = self.rooms.get_mut(room_id).unwrap();
        let Some(s) = room.spect.specs.iter_mut().find(|s| s.idx == spect && s.seed == seed_role::ASKED && s.seed_state == "asked") else {
            return err(ERR_SEED_NOT_ASKED);
        };
        s.seed_state = if accept { "granted" } else { "refused" };
        if let Some(tx) = self.relay.as_ref() {
            let _ = tx.send(RelayCmd::SeedAnswer { room: rr, spect, accept });
        }
        if self.evlog.on {
            self.evlog.push(Some(room_id), Some(rr), "join_answer", vec![("spect", spect.into()), ("accept", accept.into())]);
        }
        self.seed_state(room_id)
    }

    /// A `seed` SpectateRoom "take": the room's parent must have registered its uploader.
    pub(crate) fn seed_check_room(&self, room_id: &str) -> Result<(), ServerResponse> {
        if !self.cfg.rejoin || !self.spect_store() {
            return Err(err(ERR_SEED_OFF));
        }
        let ok = self.rooms.get(room_id).map_or(false, |r| r.in_game && r.spect.specs.iter().any(|s| s.seed == seed_role::HOST));
        if ok {
            Ok(())
        } else {
            Err(err(ERR_SEED_NO_HOST))
        }
    }

    /// After a successful `seed` SpectateRoom (take) / RejoinRoom: the registration of the answer gets seed role `r`
    /// (ASKED waits for the parent; OWN is granted at the relay at once). Nothing with `--seed off` or without an
    /// uploader.
    pub(crate) fn seed_mark(&mut self, room_id: &str, answer: &ServerResponse, r: u8) {
        if !self.cfg.seed {
            return;
        }
        let ServerResponse::Spectating { spect, .. } = answer else { return };
        let Some(room) = self.rooms.get_mut(room_id) else { return };
        if !room.spect.specs.iter().any(|s| s.seed == seed_role::HOST) {
            return;
        }
        let Some(s) = room.spect.specs.iter_mut().find(|s| s.idx == *spect) else { return };
        s.seed = r;
        s.seed_state = if r == seed_role::OWN || r == seed_role::WATCH { "granted" } else { "asked" };
        if let (Some((_, rr)), Some(tx)) = (s.ticket.as_ref(), self.relay.as_ref()) {
            let _ = tx.send(RelayCmd::SeedRole { room: *rr, spect: *spect, role: r });
        }
    }
}
