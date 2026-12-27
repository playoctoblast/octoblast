//! 3.5 ODA-YETKI (docs/v35/ODA-YETKI.md; PLAN §8.1 rulings 213 and 214): two powers of the owner of a room on a dedicated
//! (internet) server. A child module of `lobby`, like `lobby_private`. Only a dedicated server with `--owner-ops on` (the
//! default in `--mode dedicated`; [`LobbyConfig::owner_ops`]) takes them; a LAN server never does (ruling 210: the room's own
//! device leaving closes a LAN room, and its server lives on that device, so handing the room on makes no sense there).
//!
//! * `CloseRoom` (ruling 213): the owner closes the room at once with [`Lobby::close_room_now`] (ODA-KAPAT's path): the room is
//!   erased, so every member's next request answers "Oda bulunamadi." (the apps' existing RoomClosed card); a running match's
//!   relay room is closed (its sessions get BYE ROOM_CLOSED); spectators lose their registrations; the room leaves the list.
//!   The owner's own answer is LeftRoom. Works in the lobby and during a match. Event log: `room_close` why `owner_closed`.
//! * `TransferHost` (ruling 214): the owner makes another seat the owner. Refused unless the sender is the current owner
//!   (token checked first, as for every seat request), no match runs, and the target is a real player seated in the room
//!   (not the sender, not a party guest; spectators are never seats), present now (polled within the host-absent window, so
//!   host migration does not hand the room straight on), and, in a room with host migration, able to be a match parent
//!   (`caps.parent`). The new owner gets every owner power (start, settings, kick, close, transfer back, a private room's code);
//!   the old one is an ordinary member. Chat "[Sistem] Oda sahibi artik X." (host migration's line). Event log: `host_change`
//!   (`slot`, `from`, `why` "transfer"). The answer is the sender's RoomState.
//!
//!   Why lobby only: the room's owner and the running match's parent are different seats in a host-migration room (the parent
//!   is fixed at StartGame), but in a room without host migration the launch of every poll takes its parent role from the
//!   owner flag (`launch_for`), so a change during a match would hand out a second "parent" launch. During a match the owner
//!   who leaves is handed on by host migration as before.
//! * With the feature off (or in LAN mode) both requests are refused exactly like an unknown request ("Gecersiz istek.", a
//!   strike), so the server is byte for byte the one before ODA-YETKI.

use std::time::{Duration, Instant};

use super::*;

pub const ERR_CLOSE_NOT_HOST: &str = "Sadece oda sahibi odayi kapatabilir!";
pub const ERR_TRANSFER_NOT_HOST: &str = "Sadece oda sahibi sahipligi devredebilir!";
pub const ERR_TRANSFER_BAD: &str = "Sahiplik bu oyuncuya verilemez.";
pub const ERR_TRANSFER_IN_GAME: &str = "Oyun suruyor; sahiplik oyundan sonra devredilir.";

/// The requests of this module.
pub fn is_owner_request(r: &ClientRequest) -> bool {
    matches!(r, ClientRequest::CloseRoom { .. } | ClientRequest::TransferHost { .. })
}

impl Lobby {
    /// The server takes CloseRoom / TransferHost (a dedicated server with the feature on).
    pub fn owner_ops_on(&self) -> bool {
        self.cfg.owner_ops && self.cfg.mode == mode::DEDICATED
    }

    /// CloseRoom (module doc).
    pub(super) fn close_room_req(&mut self, room_id: &str, slot: u8, tok: &Option<String>) -> ServerResponse {
        if !self.owner_ops_on() {
            return err("Gecersiz istek.");
        }
        let Some(room) = self.rooms.get(room_id) else {
            self.evlog.reject(None, None, "not_found");
            return err("Oda bulunamadi.");
        };
        let rr = room.relay_room;
        if !self.check_token(room, slot, tok) || room.party.is_virtual(slot) {
            if let Some(m) = self.kicked_answer(room_id, tok) {
                self.evlog.reject(Some(room_id), rr, "kicked");
                return err(m);
            }
            self.evlog.reject(Some(room_id), rr, "unauthorized");
            self.unauthorized();
            return err("Yetkisiz istek.");
        }
        if !room.players.iter().any(|p| p.slot == slot) {
            self.evlog.reject(Some(room_id), rr, "not_seated");
            return err("Bu slot odada degil.");
        }
        if !room.players.iter().any(|p| p.slot == slot && p.is_host) {
            self.evlog.reject(Some(room_id), rr, "not_host");
            return err(ERR_CLOSE_NOT_HOST);
        }
        self.close_room_now(room_id, "owner_closed");
        ServerResponse::LeftRoom
    }

    /// TransferHost (module doc).
    pub(super) fn transfer_host(&mut self, room_id: &str, slot: u8, tok: &Option<String>, target: u8) -> ServerResponse {
        if !self.owner_ops_on() {
            return err("Gecersiz istek.");
        }
        let absent = Duration::from_secs(self.cfg.host_absent_secs);
        let refused: std::cell::Cell<Option<&'static str>> = std::cell::Cell::new(None);
        let moved: std::cell::Cell<Option<u8>> = std::cell::Cell::new(None);
        let (rf, mv) = (&refused, &moved);
        let resp = self.slot_op(room_id, slot, tok, move |room, slot, _| {
            if !room.players.iter().any(|p| p.slot == slot && p.is_host) {
                rf.set(Some("not_host"));
                return Some(err(ERR_TRANSFER_NOT_HOST));
            }
            if room.in_game {
                rf.set(Some("in_game"));
                return Some(err(ERR_TRANSFER_IN_GAME));
            }
            let now = Instant::now();
            let ok = target != slot
                && !room.party.is_virtual(target)
                && room.players.iter().any(|p| p.slot == target)
                && room.present(target, now, absent)
                && (!room.hostmig || room.caps_of(target).parent);
            if !ok {
                rf.set(Some("bad_target"));
                return Some(err(ERR_TRANSFER_BAD));
            }
            for p in room.players.iter_mut() {
                p.is_host = p.slot == target;
                if p.slot == target {
                    p.ready = true;
                }
            }
            let name = room.players.iter().find(|p| p.slot == target).map(|p| p.name.clone()).unwrap_or_default();
            room.push_chat(format!("[Sistem] Oda sahibi artik {}.", name));
            mv.set(Some(target));
            None
        });
        let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
        if let Some(code) = refused.get() {
            self.evlog.reject(Some(room_id), rr, code);
        }
        if let Some(t) = moved.get() {
            if self.evlog.on {
                let f = vec![("slot", t.into()), ("from", slot.into()), ("why", "transfer".into())];
                self.evlog.push(Some(room_id), rr, "host_change", f);
            }
        }
        resp
    }

    /// `features` "owner_ops" in the list and `owner_ops: true` in the room states, only with the feature on.
    pub fn extend_owner_ops(&self, x: &mut ServerResponseExt) {
        if !self.owner_ops_on() {
            return;
        }
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    if self.rooms.contains_key(&s.s.room_id) {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_OWNER_OPS.to_string());
                    }
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => {
                if self.rooms.contains_key(&room.room_id) {
                    room.owner_ops = Some(true);
                }
            }
            _ => {}
        }
    }

    /// 3.5 SURUM-BILDIRIM: `latest` (the operator's newest released version) in every room list of a dedicated server; nothing
    /// in LAN mode or while unset (the line is then byte-identical to a server before SURUM-BILDIRIM).
    pub fn extend_latest(&self, x: &mut ServerResponseExt) {
        if self.cfg.mode != mode::DEDICATED {
            return;
        }
        if let (Some(l), ServerResponseExt::RoomList { latest, .. }) = (self.cfg.latest.as_ref(), x) {
            *latest = Some(l.clone());
        }
    }
}
