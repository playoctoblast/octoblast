//! V22 online party, lobby side (docs/V22_PARTY_NET.md): a device puts its
//! local players 2..8 into its room with `SetLocalPlayers`. Each becomes a
//! [`LobbyPlayer`] of its own free slot with `owner_slot` = the device's
//! slot (in the extended response, [`ServerResponseExt`]): never the host,
//! no ticket, no token, `ip` empty, `ready`/`net_state`/`rtt_ms` mirrored
//! from the owner. Real + virtual players are at most `max_players` (8)
//! and the per-IP caps count virtual players under the owner's address. The
//! owner's leave or prune removes them; StartGame issues tickets for real
//! players only and sends the relay `RelayCmd::SetVirtuals` right after the
//! room's OpenRoom; the owner's launch lists them (`party`, ascending slot =
//! the PARTY_INPUT key order). Behind `LobbyConfig::party` (the server's
//! `--party`); off: SetLocalPlayers is refused and no response carries a
//! V22 field.
//!
//! This module is a child of `lobby` (its hooks there stay one line each).

use std::collections::BTreeMap;
use std::net::IpAddr;
use std::time::Instant;

use super::{clean_name, err, Lobby, LobbyRoom};
use crate::proto::lobby::*;
use crate::relay::vstation::{game_name, VirtualSpec};

/// The feature name a party server lists in `RoomSummary.features`.
pub const FEATURE_PARTY: &str = "party";
/// Local players of one device besides itself, at most.
pub const LOCAL_PLAYERS_MAX: usize = 7;

/// The server's ASCII Turkish refusals (user-facing text).
pub const ERR_NO_ROOM: &str = "Odada yeterli yer yok.";
pub const ERR_IN_GAME: &str = "Mac suruyor; yerel oyuncular mactan sonra eklenir.";
pub const ERR_PARTY_OFF: &str = "Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor.";
pub const ERR_IP_CAP: &str = "Bu baglantidan cok fazla oyuncu var.";

/// One virtual player of a room.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VPlayer {
    pub owner: u8,
    pub game_name: String,
    pub color: u8,
}

/// The virtual players of a lobby room, by slot.
#[derive(Clone, Debug, Default)]
pub struct RoomParty {
    pub virtuals: BTreeMap<u8, VPlayer>,
}

impl RoomParty {
    pub fn is_virtual(&self, slot: u8) -> bool {
        self.virtuals.contains_key(&slot)
    }

    pub fn owner_of(&self, slot: u8) -> Option<u8> {
        self.virtuals.get(&slot).map(|v| v.owner)
    }

    /// The owner's virtual slots, ascending (the key order).
    pub fn of_owner(&self, owner: u8) -> Vec<u8> {
        self.virtuals.iter().filter(|(_, v)| v.owner == owner).map(|(s, _)| *s).collect()
    }

    /// What the relay gets at StartGame.
    pub fn specs(&self) -> Vec<VirtualSpec> {
        self.virtuals
            .iter()
            .map(|(s, v)| VirtualSpec { slot: *s, owner_slot: v.owner, name: v.game_name.clone(), color: v.color })
            .collect()
    }

    /// `ready`, `net_state`, `rtt_ms` of every virtual player from its
    /// owner (RoomDetail as sent).
    pub fn mirror(&self, players: &mut [LobbyPlayer]) {
        let owners: Vec<(u8, bool, Option<String>, Option<u32>)> =
            players.iter().map(|p| (p.slot, p.ready, p.net_state.clone(), p.rtt_ms)).collect();
        for p in players.iter_mut() {
            let Some(o) = self.owner_of(p.slot) else { continue };
            if let Some((_, ready, st, rtt)) = owners.iter().find(|x| x.0 == o) {
                p.ready = *ready;
                p.net_state = st.clone();
                p.rtt_ms = *rtt;
            }
            p.ip = String::new();
            p.is_host = false;
        }
    }
}

/// The owner in `slot` left (LeaveRoom, prune): its virtual players go too.
/// Returns how many were removed.
pub(super) fn owner_left(room: &mut LobbyRoom, slot: u8) -> usize {
    let vs = room.party.of_owner(slot);
    for v in &vs {
        room.party.virtuals.remove(v);
        room.bets_forget(*v);   // v3.1 BAHIS2: a guest's picks go with it
        room.players.retain(|p| p.slot != *v);
        room.peers.remove(v);
        room.last_seen.remove(v);
    }
    vs.len()
}

/// After a prune: virtual players whose owner is no longer seated go.
pub(super) fn prune_orphans(room: &mut LobbyRoom) {
    let gone: Vec<u8> = room
        .party
        .virtuals
        .iter()
        .filter(|(_, v)| !room.players.iter().any(|p| p.slot == v.owner && !room.party.is_virtual(p.slot)))
        .map(|(_, v)| v.owner)
        .collect();
    for o in gone {
        owner_left(room, o);
    }
}

impl Lobby {
    /// `SetLocalPlayers`: replace the device's virtual players.
    pub(super) fn set_local_players(
        &mut self,
        room_id: &str,
        slot: u8,
        player_token: &Option<String>,
        players: Vec<LocalPlayerSpec>,
        peer_ip: IpAddr,
    ) -> ServerResponse {
        if !self.cfg.party {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            self.evlog.reject(self.rooms.contains_key(room_id).then_some(room_id), rr, "party_off");
            return err(ERR_PARTY_OFF);
        }
        // the device's IP use without its current virtual players
        let ip_cap = if self.hide_ip() {
            let (_, used) = self.ip_usage(peer_ip);
            let mine = self.rooms.get(room_id).map_or(0, |r| r.party.of_owner(slot).len());
            Some((used.saturating_sub(mine), self.cfg.max_players_per_ip))
        } else {
            None
        };
        let n = players.len();
        let mut rejected: Option<(&'static str, &'static str)> = None;
        let mut changed = false;
        // slot_op refuses a virtual slot (G-V1)
        let resp = self.slot_op(room_id, slot, player_token, |room, slot, _| {
            if room.in_game {
                rejected = Some(("in_game", ERR_IN_GAME));
                return Some(err(ERR_IN_GAME));
            }
            let mine = room.party.of_owner(slot);
            // the rows that stay: real players and other devices' virtual
            // players (counted, never `len - mine`: G-V1)
            let others = room.players.iter().filter(|p| room.party.owner_of(p.slot) != Some(slot)).count();
            if n > LOCAL_PLAYERS_MAX || others + n > room.max_players {
                rejected = Some(("room_full", ERR_NO_ROOM));
                return Some(err(ERR_NO_ROOM));
            }
            if let Some((used, cap)) = ip_cap {
                if used + n > cap {
                    rejected = Some(("ip_cap", ERR_IP_CAP));
                    return Some(err(ERR_IP_CAP));
                }
            }
            // slots: the device's own first (stable when the count stays),
            // then the lowest free ones
            let mut free: Vec<u8> = mine.clone();
            for s in 0..8u8 {
                if free.len() >= n {
                    break;
                }
                if !free.contains(&s) && !room.players.iter().any(|p| p.slot == s) {
                    free.push(s);
                }
            }
            free.truncate(n);
            free.sort_unstable();
            let owner_ip = room.peers.get(&slot).copied();
            let owner_name = room.players.iter().find(|p| p.slot == slot).map(|p| p.name.clone()).unwrap_or_default();
            let before: Vec<(u8, String)> = mine
                .iter()
                .filter_map(|s| room.players.iter().find(|p| p.slot == *s).map(|p| (*s, p.name.clone())))
                .collect();
            owner_left(room, slot);
            let mut names = Vec::new();
            for (spec, s) in players.iter().zip(free.iter().copied()) {
                let name = clean_name(&spec.name); // SEC1-19
                let name = if name.is_empty() { format!("Oyuncu {}", s + 1) } else { name };
                let gname = game_name(if spec.game_name.trim().is_empty() { &name } else { &spec.game_name }, s);
                room.party.virtuals.insert(s, VPlayer { owner: slot, game_name: gname, color: spec.color.unwrap_or(s) & 0x0F });
                // G-V2: no old token (a pruned player's) acts for this slot
                room.tokens.remove(&s);
                room.players.push(LobbyPlayer {
                    slot: s,
                    name: name.clone(),
                    ip: String::new(),
                    game_udp_port: BASE_GAME_UDP_PORT + s as u16,
                    ready: false,
                    is_host: false,
                    net_state: None,
                    rtt_ms: None,
                });
                if let Some(ip) = owner_ip {
                    room.peers.insert(s, ip);
                }
                room.last_seen.insert(s, Instant::now());
                names.push((s, name));
            }
            room.players.sort_by_key(|p| p.slot);
            changed = before != names;
            if changed {
                if names.is_empty() {
                    room.push_chat(format!("[Sistem] {} yerel oyunculari cikardi.", owner_name));
                } else {
                    let list: Vec<String> = names.iter().map(|x| x.1.clone()).collect();
                    room.push_chat(format!("[Sistem] {} ile ayni cihazdan: {}.", owner_name, list.join(", ")));
                }
            }
            None
        });
        if let Some((code, _)) = rejected {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            self.evlog.reject(Some(room_id), rr, code);
        } else if changed && self.evlog.on {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            let slots = self.rooms.get(room_id).map(|r| r.party.of_owner(slot)).unwrap_or_default();
            self.evlog.push(Some(room_id), rr, "party_set", vec![("slot", slot.into()), ("virtuals", slots.into())]);
        }
        resp
    }

    /// The response as the server writes it: the V22 fields of `r` filled
    /// in (none while the party flag is off, so it is byte-identical), then
    /// the V3-HOSTMIG ones (only for rooms with host migration).
    pub fn extend(&self, r: ServerResponse) -> ServerResponseExt {
        let mut x: ServerResponseExt = r.into();
        if self.cfg.party {
            self.extend_party(&mut x);
        }
        if self.cfg.hostmig {
            self.extend_hostmig(&mut x);
        }
        // v3.1 NAME-SEAT: every room, whatever the flags (absent until the relay seated someone)
        self.extend_seats(&mut x);
        // 3.5 VI-1: why a "gone" player is gone, and who left the room
        self.extend_leave(&mut x);
        // v3.1 LCAP + B10: rooms created with l_max only
        self.extend_lcap(&mut x);
        // v3.1 B13: the picks of a running match (servers started with --bets)
        self.extend_bets(&mut x);
        // 3.5 SEY-7: spectator fields (servers started with --spectate on) and the SPECT_* codes
        self.extend_spect(&mut x);
        // 3.5 ODA-YETKI: the owner's CloseRoom / TransferHost (dedicated servers with --owner-ops on)
        self.extend_owner_ops(&mut x);
        // 3.5 SURUM-BILDIRIM: the newest released version in the room list (dedicated servers whose operator set it)
        self.extend_latest(&mut x);
        // 3.7 W-LIDER: `stats` in the room states and the list (dedicated servers with --stats on)
        self.extend_stats(&mut x);
        // 3.7 P-LANCAST: `cast_rooms` in the dedicated list (--lan-cast on), `cast_ok` / `cast` in a LAN room's state
        self.extend_cast(&mut x);
        x
    }

    /// v3.1 NAME-SEAT: `aid` of every player the relay has seated in the
    /// running match (the latched SeatMap, `LobbyRoom::aids`).
    fn extend_seats(&self, x: &mut ServerResponseExt) {
        let room = match x {
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => room,
            _ => return,
        };
        let Some(lr) = self.rooms.get(&room.room_id).filter(|r| r.in_game) else {
            return;
        };
        for p in room.players.iter_mut() {
            p.aid = lr.aids.get(&p.p.slot).copied();
            // v3.1 B9: only a raised mark is listed
            p.slow = lr.slow.get(p.p.slot as usize).copied().filter(|m| *m > 0);
        }
        // 3.7 X-GIRIS (H-125): the members the open session went on without, and the seats a newcomer may take in it now
        if let Some(inside) = lr.ds_slots {
            let slots: Vec<u8> =
                lr.players.iter().map(|p| p.slot).filter(|s| *s < 8 && inside & (1 << s) == 0 && !lr.party.is_virtual(*s)).collect();
            if !slots.is_empty() {
                room.left_out = Some(LeftOut { slots, seats: self.take_seats(lr) });
            }
        }
    }

    /// 3.5 VI-1: `gone_why` "left" for a player whose relay state is "gone" because it left on purpose (a virtual
    /// player follows its owner, like its net_state), and `departed` (the room's newest departures).
    fn extend_leave(&self, x: &mut ServerResponseExt) {
        let room = match x {
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => room,
            _ => return,
        };
        let Some(lr) = self.rooms.get(&room.room_id) else {
            return;
        };
        if !lr.departed.is_empty() {
            room.departed = Some(lr.departed.clone());
        }
        if lr.left.is_empty() && lr.nobind.is_empty() {
            return;
        }
        for p in room.players.iter_mut() {
            let key = lr.party.owner_of(p.p.slot).unwrap_or(p.p.slot);
            if p.p.net_state.as_deref() == Some("gone") && lr.left.contains(&key) {
                p.gone_why = Some("left".to_string());
            } else if p.p.net_state.as_deref() == Some("gone") && lr.nobind.contains(&key) {
                // 3.6 A-BAGLANAMAYAN (H-110): its relay session never came up; dropped from the starting match
                p.gone_why = Some("nobind".to_string());
            }
        }
    }

    /// V3-HOSTMIG F2: `features` "hostmig" and `rehome_of` in the room
    /// list, the seats' caps and the running match in the room state, the
    /// ROOM_MOVED code; nothing for a room without host migration.
    fn extend_hostmig(&self, x: &mut ServerResponseExt) {
        let fill = |room_id: &str, room: &mut RoomDetailExt| {
            let Some(lr) = self.rooms.get(room_id).filter(|r| r.hostmig) else {
                return;
            };
            for p in room.players.iter_mut() {
                p.caps = lr.caps.get(&p.p.slot).cloned();
            }
            if let (true, Some(mp)) = (lr.in_game, lr.match_parent) {
                room.match_ = Some(MatchInfo { parent_slot: mp, host_statue: lr.match_host_statue, parent_lost: lr.match_parent_lost });
            }
        };
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    if let Some(lr) = self.rooms.get(&s.s.room_id).filter(|r| r.hostmig) {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_HOSTMIG.to_string());
                        s.rehome_of = lr.rehome_of.clone();
                    }
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } => fill(&room.room_id.clone(), room),
            ServerResponseExt::RoomState { room, .. } => fill(&room.room_id.clone(), room),
            ServerResponseExt::Error { message, code } => {
                if message == super::ERR_ROOM_MOVED {
                    *code = Some(ERROR_ROOM_MOVED.to_string());
                }
            }
            _ => {}
        }
    }

    /// V22: the party fields of `x`.
    fn extend_party(&self, x: &mut ServerResponseExt) {
        let owners = |room_id: &str, players: &mut [LobbyPlayerExt]| {
            if let Some(room) = self.rooms.get(room_id) {
                for p in players.iter_mut() {
                    p.owner_slot = room.party.owner_of(p.p.slot);
                }
            }
        };
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    s.features = Some(vec![FEATURE_PARTY.to_string()]);
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } => owners(&room.room_id.clone(), &mut room.players),
            ServerResponseExt::RoomState { room, launch } => {
                owners(&room.room_id.clone(), &mut room.players);
                if let (Some(l), Some(lr)) = (launch.as_mut(), self.rooms.get(&room.room_id)) {
                    let mine = lr.party.of_owner(l.l.assigned_slot);
                    if !mine.is_empty() {
                        l.party = Some(
                            mine.iter()
                                .map(|s| PartySlot {
                                    slot: *s,
                                    name: lr.players.iter().find(|p| p.slot == *s).map(|p| p.name.clone()).unwrap_or_default(),
                                })
                                .collect(),
                        );
                    }
                }
            }
            _ => {}
        }
    }

    /// The JSON line the server sends for `r` (without the newline).
    pub fn response_line(&self, r: ServerResponse) -> String {
        serde_json::to_string(&self.extend(r)).unwrap_or_default()
    }
}
