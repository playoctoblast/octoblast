//! 3.5 SEY-7: the lobby side of spectators (docs/v35/SEY-7.md; wire in docs/v31/SEY_PROTOCOL.md §4 and §8.1). A child
//! module of `lobby`, like `lobby_lcap` and `lobby_bets`; its hooks in `lobby.rs` stay one line each.
//!
//! - **Who can watch.** Only a dedicated server started with `--spectate on` ([`LobbyConfig::spectate`], the relay's
//!   flag too); anything else answers `SPECT_OFF` and shows no feature. A room is watchable while its owner (outside a
//!   match) or its match parent (during a match, fixed at StartGame) sent a `watch` identity; a running match also
//!   needs the parent's `engine` and a relay room. Rooms that are not watchable look exactly as before 3.5.
//! - **Spectators are not players.** They live in [`RoomSpect`], never in `players`, `tokens`, `last_seen`, `net`,
//!   `peers` or `caps`: `max_players`, `player_count`, `elect_host`, `START_TIMEOUT`, the room's emptiness, the voice
//!   directory and the per-IP player caps cannot see them. A spectator's token opens no player slot (`check_token`
//!   reads `tokens` only).
//! - **Registration.** `SpectateRoom` takes the lowest free index 0..7 (at most 8 per room and 32 per server) and a
//!   fresh token; the registration lives until `LeaveSpectate`, 30 s without `PollSpectate`
//!   ([`SPECT_POLL_TIMEOUT`]) or the room's end. Names are cleaned like player names.
//! - **Tickets.** One per spectator and relay room, made at `StartGame` for every registered spectator whose `watch`
//!   equals the match parent's (right after `OpenRoom`: `RelayCmd::SetSpect`, then one `RelayCmd::AddSpectator` each),
//!   or at once for `mode "now"` while such a match runs. The ticket is the same `b2t1.<id>.<secret>` text as a seat's
//!   and only ever travels inside the B2L/3 channel (SEC-2: `Spectating.launch.ticket` is part of the sealed answer).
//!   When the relay room closes (match end, start failure) the tickets are gone and the registration goes back to
//!   "waiting" for the next StartGame.
//! - **REJOIN-1** (`--rejoin on`, docs/v35/REJOIN-1.md): at the StartGame of a watchable match every real player gets a
//!   return key (128 random bits, 32 hex), bound to its slot and this relay room, in its own launch only. A dropped
//!   player (relay state "gone", or the match parent under a host statue) sends `RejoinRoom room slot key watch`; with
//!   the seat's current key it becomes a *returning station*: a spectator registration marked with its slot and DS aid,
//!   whose ticket the relay lets drive that seat (`RelayCmd::AddRejoiner`). The key is spent by the request: the answer
//!   carries a new one (a copied or replayed key opens nothing). A newer RejoinRoom of the seat replaces the older
//!   returning station. Keys and returning stations go with the match (relay room close, start failure).
//! - **States** (`SpectView.state`): "ticket" (a ticket for the running relay room), "waiting" (no match, or `mode
//!   "next"` during one), "unwatchable" (the running match cannot be watched by this spectator: its parent sent no
//!   `watch` / `engine`, or another `watch`).

use std::net::IpAddr;
use std::sync::mpsc::Sender;
use std::time::{Duration, Instant};

use super::{clean_name, ct_eq, err, token, Lobby, LobbyRoom};
use crate::proto::crypto::Ticket;
use crate::proto::lobby::*;
use crate::server::RelayCmd;
use crate::spect_wire::{SPECT_PER_ROOM, SPECT_PER_SERVER};

/// A registration silent this long is dropped (SEY_PROTOCOL §4.4 `SPECT_POLL_TIMEOUT`).
pub const SPECT_POLL_TIMEOUT: Duration = Duration::from_secs(30);

/// User-facing refusals (ASCII Turkish like the lobby's other lines; the final copy is SEY-9's text approval).
pub const ERR_SPECT_OFF: &str = "Bu oda izlenemiyor.";
pub const ERR_SPECT_BUILD: &str = "Bu oda baska bir surumde.";
pub const ERR_SPECT_FULL: &str = "Izleyici yeri dolu (8/8).";
pub const ERR_SPECT_SERVER_FULL: &str = "Sunucuda izleyici yeri dolu (32/32).";
pub const ERR_SPECT_NOT_FOUND: &str = "Izleyici kaydi bulunamadi.";
pub const ERR_SPECT_BAD: &str = "Gecersiz izleme istegi.";
/// REJOIN-1 refusals (ASCII Turkish like the lobby's other lines; the app shows its own approved text by the code).
pub const ERR_REJOIN_OFF: &str = "Bu odada maca geri donulemez.";
pub const ERR_REJOIN_ENDED: &str = "Mac bitti; geri donulemez.";
pub const ERR_REJOIN_DENIED: &str = "Geri donus anahtari gecersiz.";
pub const ERR_REJOIN_LIVE_SEAT: &str = "Bu oyuncu zaten macta.";
/// BOT-1 refusals (ASCII Turkish like the lobby's other lines; the app shows its own text by the code).
pub const ERR_TAKE_OFF: &str = "Bu macta bilgisayar oyuncusunun yerine gecilemez.";
pub const ERR_TAKE_NONE: &str = "Bos bilgisayar oyuncusu yeri kalmadi.";

/// The `Error.code` of one of the messages above (None for every other message).
pub fn spect_code(message: &str) -> Option<&'static str> {
    Some(match message {
        ERR_SPECT_OFF => SPECT_OFF,
        ERR_SPECT_BUILD => SPECT_BUILD,
        ERR_SPECT_FULL => SPECT_FULL,
        ERR_SPECT_SERVER_FULL => SPECT_SERVER_FULL,
        ERR_SPECT_NOT_FOUND => SPECT_NOT_FOUND,
        ERR_REJOIN_OFF => REJOIN_OFF,
        ERR_REJOIN_ENDED => REJOIN_ENDED,
        ERR_REJOIN_DENIED => REJOIN_DENIED,
        ERR_REJOIN_LIVE_SEAT => REJOIN_LIVE_SEAT,
        ERR_TAKE_OFF => TAKE_OFF,
        ERR_TAKE_NONE => TAKE_NONE,
        lobby_seed::ERR_SEED_OFF => SEED_OFF,
        lobby_seed::ERR_SEED_NOT_PARENT => SEED_NOT_PARENT,
        lobby_seed::ERR_SEED_NO_HOST => SEED_NO_HOST,
        lobby_seed::ERR_SEED_NOT_ASKED => SEED_NOT_ASKED,
        _ => return lobby_cast::cast_code(message),
    })
}

/// watch8: the first 16 hex digits of a (valid) watch identity as 8 bytes.
fn watch8(w: &str) -> Option<[u8; 8]> {
    if !watch_valid(w) {
        return None;
    }
    let mut out = [0u8; 8];
    for (i, b) in out.iter_mut().enumerate() {
        *b = u8::from_str_radix(&w[2 * i..2 * i + 2], 16).ok()?;
    }
    Some(out)
}

/// One registered spectator.
struct Spectator {
    idx: u8,
    name: String,
    token: String,
    /// its app's full watch identity (64 hex)
    watch: String,
    last_poll: Instant,
    /// the ticket for relay room `ticket_room` (valid until that relay room closes)
    ticket: Option<(Ticket, u32)>,
    /// the running match cannot be watched by this spectator
    unwatchable: bool,
    /// the relay's last SpectState for it ("bound" while a session is up); information only
    bound: bool,
    /// REJOIN-1: Some((slot, aid)) = a returning station of that seat
    rejoin: Option<(u8, u8)>,
    /// BOT-1: a newcomer for a computer player's seat (`mode "take"`); the seat the relay named once it is a human seat
    take: bool,
    take_aid: Option<u8>,
    /// 3.6 KATIL-1: the source address a returning station registered from (for the room's kick count)
    peer: Option<IpAddr>,
    /// 3.6 A-YERINE-GEC (H-120): the relay's newest round trip of its driving session (RelayEvent::SpectRtt; None = no sample)
    rtt_ms: Option<u32>,
    /// 3.6 A-YERINE-GEC (H-119): a newcomer that sent no name; "Bomber" while it waits, "Bomber<seat>" once the relay names its seat
    unnamed: bool,
    /// 3.6 DURUM-ROLE: the registration's seed role (`crate::seed_wire::seed_role`: NONE, HOST = the match parent's
    /// uploader, ASKED, OWN) and its newest state ("asked", "granted", ... `JoinAsk.state`)
    seed: u8,
    seed_state: &'static str,
    /// 3.7 P-LANCAST: the room owner's cast registration (`lobby_cast`): never counted, listed or voiced as a spectator
    cast: bool,
}

/// A room's spectator state (a field of `LobbyRoom`).
#[derive(Default)]
pub(super) struct RoomSpect {
    /// the watch identity each seat sent (CreateRoom / JoinRoom); only a seated slot's entry is read
    watch: std::collections::HashMap<u8, String>,
    /// REPLAY-SIMID: the simulation watch identity each seat sent (CreateRoom / JoinRoom `sim`, 64 hex)
    sim: std::collections::HashMap<u8, String>,
    specs: Vec<Spectator>,
    /// the match parent's watch, fixed at StartGame; Some only while the running match is watchable
    match_watch: Option<String>,
    /// REJOIN-1: the current return key of each real player's slot in the running match (`--rejoin on` only)
    rejoin_keys: std::collections::HashMap<u8, String>,
    /// BOT-1: the seats whose app sent `take` (CreateRoom / JoinRoom), and the running match's computer seats as the
    /// match parent's game shows them (`PollRoom.com`; cleared with the match)
    take_caps: std::collections::HashSet<u8>,
    com: Option<u8>,
    /// GEC-1 (`docs/v35/GEC-1.md`): the running match's EMPTY seats as the match parent's game shows them (`PollRoom.free`;
    /// its game reports none in a team match; cleared with the match)
    free: Option<u8>,
    /// 3.7 N-DONUS (H-424): the registrations (index -> its token, so a later registration on the same index is not taken
    /// for it) whose returning session the relay gave its seat back (SpectState [`crate::spect_wire::LIVE_STATE`],
    /// REJOIN_LIVE) and that is still up; the room's rows show that seat connected
    driving: std::collections::HashMap<u8, String>,
    /// 3.7 N-CILA (N-HOSTDONUS KI-4): the same for a session that ended and whose registration still stands: the app's
    /// `LeaveSpectate` (the menu's leave) often comes a moment after its session's end, and names the reason
    drove: std::collections::HashMap<u8, String>,
}

impl RoomSpect {
    /// 3.6 KATIL-1: (slot, name) of the returning stations whose seat is not in `players` (the host kicked that player and it came
    /// back with "Oyuna dön"): the room's player list shows them while they play.
    pub(super) fn rejoiners_without_seat(&self, players: &[LobbyPlayer]) -> Vec<(u8, String)> {
        let mut out: Vec<(u8, String)> = Vec::new();
        for s in &self.specs {
            if let Some((slot, _)) = s.rejoin {
                if slot < 8 && !players.iter().any(|p| p.slot == slot) && !out.iter().any(|(o, _)| *o == slot) {
                    out.push((slot, s.name.clone()));
                }
            }
        }
        out
    }

    /// 3.7 N-DONUS (H-424): (slot, round trip) of every returning station that drives its seat again (the relay's REJOIN_LIVE,
    /// its session still up). The relay's member state of that slot stays "gone" (the seat's own session ended; the return is a
    /// spectator session), so the room's rows would show a player who plays as gone, and as never connected once its old lobby
    /// seat timed out (16 Dec 2026 live, H-424); [`LobbyRoom::detail`] shows these seats connected with this ping instead.
    pub(super) fn driving_returners(&self) -> Vec<(u8, u32)> {
        self.specs
            .iter()
            .filter(|s| self.driving.get(&s.idx) == Some(&s.token))
            .filter_map(|s| s.rejoin.map(|(slot, _)| (slot, s.rtt_ms.unwrap_or(0))))
            .collect()
    }

    pub(super) fn set_watch(&mut self, slot: u8, w: Option<String>) {
        match w {
            Some(w) => {
                self.watch.insert(slot, w);
            }
            None => {
                self.watch.remove(&slot);
            }
        }
    }

    /// REPLAY-SIMID: the seat's simulation watch identity (`sim` of CreateRoom / JoinRoom; None forgets it).
    pub(super) fn set_sim(&mut self, slot: u8, w: Option<String>) {
        match w {
            Some(w) => {
                self.sim.insert(slot, w);
            }
            None => {
                self.sim.remove(&slot);
            }
        }
    }

    /// The spectators the room shows (3.6 DURUM-ROLE: the match parent's uploader registration is not one).
    pub(super) fn count(&self) -> usize {
        self.specs.iter().filter(|s| s.seed != crate::seed_wire::seed_role::HOST && !s.cast).count()
    }

    /// BOT-1: the seat's app takes computer seats (`take` of CreateRoom / JoinRoom).
    pub(super) fn set_take(&mut self, slot: u8, on: bool) {
        if on {
            self.take_caps.insert(slot);
        } else {
            self.take_caps.remove(&slot);
        }
    }
}

impl LobbyRoom {
    /// The watch identity the room is watchable with now: the running match's parent's, else the owner's.
    fn spect_watch(&self) -> Option<&str> {
        if self.in_game {
            return self.spect.match_watch.as_deref();
        }
        let owner = self.players.iter().find(|p| p.is_host)?;
        self.spect.watch.get(&owner.slot).map(|s| s.as_str())
    }

    fn spect_state(&self, s: &Spectator) -> &'static str {
        if self.in_game && s.unwatchable {
            "unwatchable"
        } else if self.in_game && s.ticket.as_ref().map_or(false, |(_, rr)| Some(*rr) == self.relay_room) {
            "ticket"
        } else {
            "waiting"
        }
    }

    fn spect_view(&self) -> SpectView {
        SpectView {
            room_name: self.room_name.clone(),
            in_game: self.in_game,
            players: self
                .players
                .iter()
                .map(|p| SpectPlayer { name: p.name.clone(), aid: if self.in_game { self.aids.get(&p.slot).copied() } else { None } })
                .collect(),
            spectators: self.spect.count() as u8,
            spectators_max: SPECT_PER_ROOM as u8,
            state: String::new(),
            match_age_s: if self.in_game { self.started.map(|t| t.elapsed().as_secs().min(u32::MAX as u64) as u32) } else { None },
            points: false,
            turbo: self.turbo, // 3.7 M-PARTI2: the room's turbo bomb (None = off)
            cush: self.cush, // 3.7 X-GIRIS (H-222): the room's late-data cushion (None = "Oyuncu")
        }
    }

    /// The answer for spectator `i` of this room.
    fn spect_answer(&self, i: usize) -> ServerResponse {
        let s = &self.spect.specs[i];
        let mut view = self.spect_view();
        view.state = self.spect_state(s).to_string();
        let launch = match (&s.ticket, self.in_game) {
            (Some((t, rr)), true) if Some(*rr) == self.relay_room => {
                Some(SpectLaunch { relay_addr: None, ticket: t.encode(), relay_room: *rr })
            }
            _ => None,
        };
        ServerResponse::Spectating { room_id: self.room_id.clone(), spect: s.idx, spect_token: s.token.clone(), view, launch }
    }

    /// StartGame, right after the relay room exists (`rr`): make the room watchable (the parent's `watch` and
    /// `engine`) and give every registered spectator of that watch its ticket; the others see "unwatchable".
    pub(super) fn spect_on_start(&mut self, tx: Option<&Sender<RelayCmd>>, rr: Option<u32>, on: bool, parent: u8, engine: Option<&str>) {
        self.spect.match_watch = None;
        for s in self.spect.specs.iter_mut() {
            s.ticket = None;
            s.unwatchable = true;
        }
        if !on {
            return;
        }
        let (Some(tx), Some(rr)) = (tx, rr) else { return };
        let w = self.spect.watch.get(&parent).cloned();
        let e = engine.and_then(|e| ENGINES.iter().position(|x| *x == e));
        let (Some(w), Some(e)) = (w, e) else { return };
        let Some(w8) = watch8(&w) else { return };
        let _ = tx.send(RelayCmd::SetSpect { room: rr, watch8: w8, host_engine: e as u8 });
        // REPLAY-SIMID: the parent's sim8 keys the stored match ("sim8"); a parent that sent none: watch8 only, as before
        if let Some(s8) = self.spect.sim.get(&parent).and_then(|s| watch8(s)) {
            let _ = tx.send(RelayCmd::SetSpectSim { room: rr, sim8: s8 });
        }
        for s in self.spect.specs.iter_mut() {
            if s.watch == w {
                let t = Ticket::random();
                let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: s.idx, ticket: t.clone() });
                s.ticket = Some((t, rr));
                s.unwatchable = false;
            }
        }
        self.spect.match_watch = Some(w);
    }

    /// The match ended or never started (the relay room is closed by the caller): tickets are void, the
    /// registrations wait for the next StartGame.
    pub(super) fn spect_match_end(&mut self) {
        self.spect.match_watch = None;
        // REJOIN-1: the return keys and the returning stations go with the match
        self.spect.rejoin_keys.clear();
        self.spect.specs.retain(|s| s.rejoin.is_none());
        // BOT-1: the newcomers go with the match too (ruling 161: no "next match" fallback); the computer seats as well
        self.spect.specs.retain(|s| !s.take);
        // 3.6 DURUM-ROLE: the match parent's uploader registration goes with the match
        self.spect.specs.retain(|s| s.seed != crate::seed_wire::seed_role::HOST);
        self.spect.com = None;
        self.spect.free = None; // GEC-1
        self.spect.driving.clear(); // 3.7 N-DONUS
        self.spect.drove.clear(); // 3.7 N-CILA
        for s in self.spect.specs.iter_mut() {
            s.ticket = None;
            s.unwatchable = false;
            s.bound = false;
        }
    }

    /// REJOIN-1: StartGame, right after [`LobbyRoom::spect_on_start`]: a return key for every real player of a watchable
    /// match (`on` = the server's `--rejoin`).
    pub(super) fn rejoin_on_start(&mut self, on: bool) {
        self.spect.rejoin_keys.clear();
        if !on || self.spect.match_watch.is_none() {
            return;
        }
        let slots: Vec<u8> = self.players.iter().map(|p| p.slot).filter(|s| !self.party.is_virtual(*s)).collect();
        for s in slots {
            self.spect.rejoin_keys.insert(s, token());
        }
    }

    /// SEC-8B (ruling 191): the host kicked `slot`; its return key goes, so a later RejoinRoom answers REJOIN_ENDED.
    pub(super) fn rejoin_forget(&mut self, slot: u8) {
        self.spect.rejoin_keys.remove(&slot);
    }

    /// 3.6 KATIL-1: the registration of a returning station (REJOIN-1) that plays the seat `slot`: (its name, the address it
    /// registered from).
    pub(super) fn rejoiner_of(&self, slot: u8) -> Option<(String, Option<IpAddr>)> {
        self.spect.specs.iter().find(|s| s.rejoin.map(|r| r.0) == Some(slot)).map(|s| (s.name.clone(), s.peer))
    }

    /// 3.6 KATIL-1: the host kicks the returning station of `slot` (it plays the seat of a player the host kicked before, or of a
    /// dropped one that came back): its registration goes (its token is told `KICKED`, or `KICK_BANNED` for the ban kick), and the
    /// relay ends its session (the seat stands still again). Returns (its index, the relay room its ticket was for).
    pub(super) fn kick_rejoiner(&mut self, slot: u8, banned: bool) -> Option<(u8, Option<u32>)> {
        let i = self.spect.specs.iter().position(|s| s.rejoin.map(|r| r.0) == Some(slot))?;
        let s = self.spect.specs.remove(i);
        self.kicked.push((s.token, banned));
        while self.kicked.len() > super::lobby_private::KICK_KEEP {
            self.kicked.remove(0);
        }
        Some((s.idx, s.ticket.map(|(_, rr)| rr)))
    }

    /// REJOIN-1: the seat `slot` is dropped from the running match: its relay session is gone (K1 statue), or it is
    /// the match parent of a room with host migration whose host statue stands.
    fn rejoin_seat_dropped(&self, slot: u8) -> bool {
        if self.hostmig && self.match_parent == Some(slot) {
            return self.match_host_statue;
        }
        self.net.get(&slot).map_or(false, |(st, _)| st == "gone")
    }

    /// REJOIN-1: the DS aid of `slot` in the running match (the match parent is aid 0; a child its latched seat).
    fn rejoin_aid(&self, slot: u8) -> Option<u8> {
        if self.match_parent == Some(slot) || (!self.hostmig && self.players.iter().any(|p| p.slot == slot && p.is_host)) {
            return Some(0);
        }
        self.aids.get(&slot).copied().filter(|a| *a != 0)
    }

    /// BOT-1: the running match takes newcomers for computer seats: every real player's app sent `take`, the match is
    /// watchable (the parent's watch identity, so a newcomer can rebuild it) and has a relay room.
    fn take_ok(&self) -> bool {
        self.in_game
            && self.relay_room.is_some()
            && self.spect.match_watch.is_some()
            && !(self.hostmig && self.match_host_statue)
            && self.players.iter().filter(|p| !self.party.is_virtual(p.slot)).all(|p| self.spect.take_caps.contains(&p.slot))
    }

    /// BOT-1: the seats nobody took yet (the parent's report minus the newcomers' seats, minus one per waiting newcomer);
    /// None = not reported. GEC-1: the empty seats (`PollRoom.free`) count too.
    fn com_free(&self) -> Option<u8> {
        self.seats_free().map(|(e, c)| e + c)
    }

    /// GEC-1: (empty seats, computer seats) nobody took yet. A waiting newcomer holds an empty seat first (the relay gives
    /// it one first: owner, 24 Nov), then a computer seat. None = the parent reported neither. Without `free` this is
    /// BOT-1's count (0, com_free) exactly.
    fn seats_free(&self) -> Option<(u8, u8)> {
        if self.spect.com.is_none() && self.spect.free.is_none() {
            return None;
        }
        let taken = self.spect.specs.iter().filter_map(|s| if s.take { s.take_aid } else { None }).fold(0u8, |b, a| b | (1u8 << (a & 7)));
        let waiting = self.spect.specs.iter().filter(|s| s.take && s.take_aid.is_none()).count() as u32;
        let e = (self.spect.free.unwrap_or(0) & !taken).count_ones();
        let c = (self.spect.com.unwrap_or(0) & !taken).count_ones();
        Some((e.saturating_sub(waiting) as u8, c.saturating_sub(waiting.saturating_sub(e)) as u8))
    }

    /// BOT-1: the newcomers of the running match (RoomDetailExt.takers).
    fn takers(&self) -> Vec<Taker> {
        let voice = self.spect_voice();
        self.spect
            .specs
            .iter()
            .filter(|s| s.take)
            .map(|s| Taker {
                name: s.name.clone(),
                aid: s.take_aid,
                done: s.take_aid.is_some(),
                rtt_ms: s.rtt_ms,
                voice: voice.iter().find(|(i, _)| *i == s.idx).map(|v| v.1),
            })
            .collect()
    }

    /// RJ-SES (docs/v35/RJ-SES.md): the voice seats of the stations that play the running match without a lobby seat:
    /// (spectator index, voice slot). A returning station whose seat left `players` (kicked, or its closed app timed out)
    /// speaks on its own slot; a newcomer whose seat the relay named (BOT-1 "taken", i.e. live) on the lowest slot that no
    /// player, no seat with a return key and no earlier newcomer uses. Plain spectators get none (SEY-7: they are not
    /// players), nor does a returning station whose app still holds its lobby seat (it has that seat's voice key).
    pub(super) fn spect_voice(&self) -> Vec<(u8, u8)> {
        let mut out: Vec<(u8, u8)> = Vec::new();
        if !self.in_game {
            return out;
        }
        let seated = |s: u8| self.players.iter().any(|p| p.slot == s);
        for sp in &self.spect.specs {
            if let Some((slot, _)) = sp.rejoin {
                if slot < 8 && !seated(slot) && !out.iter().any(|(_, v)| *v == slot) {
                    out.push((sp.idx, slot));
                }
            }
        }
        for sp in self.spect.specs.iter().filter(|s| s.take && s.take_aid.is_some()) {
            let free = (0..8u8).find(|v| !seated(*v) && !self.spect.rejoin_keys.contains_key(v) && !out.iter().any(|(_, o)| o == v));
            if let Some(v) = free {
                out.push((sp.idx, v));
            }
        }
        out
    }

    /// RJ-SES: the voice directory entries of [`Self::spect_voice`]: (slot, voice key of the registration's own token).
    pub(super) fn spect_voice_members(&self) -> Vec<(u8, String)> {
        self.spect_voice()
            .into_iter()
            .filter_map(|(i, v)| self.spect.specs.iter().find(|s| s.idx == i).map(|s| (v, super::voice_key_of(&self.voice_secret, v, &s.token))))
            .collect()
    }

    /// Drop registrations silent for [`SPECT_POLL_TIMEOUT`] (the relay forgets a ticket with `RemoveSpectator`).
    /// Returns the dropped (idx, name).
    pub(super) fn spect_prune(&mut self, now: Instant, tx: Option<&Sender<RelayCmd>>) -> Vec<(u8, String)> {
        let mut gone = Vec::new();
        self.spect.specs.retain(|s| {
            let alive = now.saturating_duration_since(s.last_poll) < SPECT_POLL_TIMEOUT;
            if !alive {
                if let (Some((_, r)), Some(tx)) = (s.ticket.as_ref(), tx) {
                    let _ = tx.send(RelayCmd::RemoveSpectator { room: *r, spect: s.idx });
                }
                gone.push((s.idx, s.name.clone()));
            }
            alive
        });
        gone
    }
}

impl Lobby {
    /// The server can have spectators at all: `--spectate on` on a dedicated server.
    fn spect_enabled(&self) -> bool {
        self.cfg.spectate && self.cfg.mode == crate::proto::wire::mode::DEDICATED
    }

    /// REJOIN-LAN: the set store and the return keys are on: the dedicated server with `--spectate on`, or a LAN server
    /// with `--rejoin on` (spectators never: [`Self::spect_enabled`] stays dedicated only).
    pub(super) fn spect_store(&self) -> bool {
        self.spect_enabled() || (self.cfg.spectate && self.cfg.rejoin && self.cfg.mode == crate::proto::wire::mode::LAN)
    }

    fn spect_total(&self) -> usize {
        self.rooms.values().map(|r| r.spect.count()).sum()
    }

    /// SpectateRoom: see the module doc.
    pub(super) fn spectate_room(&mut self, room_id: &str, player_name: &str, watch: &str, mode_: &str, peer_ip: IpAddr) -> ServerResponse {
        if mode_ == "take" {
            return self.take_room(room_id, player_name, watch, peer_ip);
        }
        if !self.spect_enabled() {
            self.evlog.reject(None, None, "spect_off");
            return err(ERR_SPECT_OFF);
        }
        if !watch_valid(watch) || !(mode_ == "now" || mode_ == "next") {
            return err(ERR_SPECT_BAD);
        }
        if !self.rate_ok(false, peer_ip) {
            self.abuse.join_limited += 1;
            self.evlog.reject(None, None, "spect_rate");
            return err(super::ERR_JOIN_RATE);
        }
        let total = self.spect_total();
        let Some(room) = self.rooms.get_mut(room_id) else {
            self.evlog.reject(None, None, "spect_not_found");
            return err(ERR_SPECT_NOT_FOUND);
        };
        let Some(rw) = room.spect_watch().map(|s| s.to_string()) else {
            self.evlog.reject(Some(room_id), room.relay_room, "spect_off");
            return err(ERR_SPECT_OFF);
        };
        if rw != watch {
            self.evlog.reject(Some(room_id), room.relay_room, "spect_build");
            return err(ERR_SPECT_BUILD);
        }
        if room.spect.specs.len() >= SPECT_PER_ROOM {
            self.evlog.reject(Some(room_id), room.relay_room, "spect_full");
            return err(ERR_SPECT_FULL);
        }
        if total >= SPECT_PER_SERVER {
            self.evlog.reject(Some(room_id), room.relay_room, "spect_server_full");
            return err(ERR_SPECT_SERVER_FULL);
        }
        let idx = (0..SPECT_PER_ROOM as u8).find(|i| !room.spect.specs.iter().any(|s| s.idx == *i)).unwrap_or(0);
        let name = clean_name(player_name);
        let name = if name.is_empty() { format!("Izleyici{}", idx + 1) } else { name };
        let mut sp = Spectator {
            idx,
            name: name.clone(),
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
            cast: false,
        };
        // "now" while a watchable match of this watch runs: the ticket at once; "next" waits for the next StartGame
        if let (true, "now", Some(rr), Some(_)) = (room.in_game, mode_, room.relay_room, room.spect.match_watch.as_ref()) {
            let t = Ticket::random();
            if let Some(tx) = self.relay.as_ref() {
                let _ = tx.send(RelayCmd::AddSpectator { room: rr, spect: idx, ticket: t.clone() });
                sp.ticket = Some((t, rr));
            }
        }
        room.spect.specs.push(sp);
        room.spect.specs.sort_by_key(|s| s.idx);
        let i = room.spect.specs.iter().position(|s| s.idx == idx).unwrap_or(0);
        if self.evlog.on {
            let rr = room.relay_room;
            self.evlog.push(Some(room_id), rr, "spect_join", vec![("spect", idx.into()), ("name", name.into())]);
        }
        room.spect_answer(i)
    }

    /// The registration `spect` of `room_id` when `tok` is its token (constant time).
    fn spect_find(&self, room_id: &str, spect: u8, tok: &str) -> Option<usize> {
        let room = self.rooms.get(room_id)?;
        let i = room.spect.specs.iter().position(|s| s.idx == spect)?;
        ct_eq(tok, &room.spect.specs[i].token).then_some(i)
    }

    /// PollSpectate: the state and, once there is one, the ticket.
    pub(super) fn poll_spectate(&mut self, room_id: &str, spect: u8, tok: &str) -> ServerResponse {
        if !self.spect_store() {
            return err(ERR_SPECT_OFF);
        }
        let Some(i) = self.spect_find(room_id, spect, tok) else {
            // 3.6 KATIL-1: the registration of a returning station the host kicked again: its token is told so (KICKED / KICK_BANNED)
            if let Some(m) = self.kicked_answer(room_id, &Some(tok.to_string())) {
                return err(m);
            }
            if self.rooms.get(room_id).map_or(false, |r| r.spect.specs.iter().any(|s| s.idx == spect)) {
                self.unauthorized();
            }
            return err(ERR_SPECT_NOT_FOUND);
        };
        let room = self.rooms.get_mut(room_id).unwrap();
        room.spect.specs[i].last_poll = Instant::now();
        room.spect_answer(i)
    }

    /// LeaveSpectate: LeftRoom (also when the room or the registration is already gone); a wrong token for a
    /// live registration is refused.
    /// 3.7 N-DONUS: `end` = the app's reason (`LeaveSpectate.end`, request_ext), logged with the event.
    pub(super) fn leave_spectate(&mut self, room_id: &str, spect: u8, tok: &str, end: Option<&str>) -> ServerResponse {
        if !self.spect_store() {
            return err(ERR_SPECT_OFF);
        }
        let live = self.rooms.get(room_id).map_or(false, |r| r.spect.specs.iter().any(|s| s.idx == spect));
        if !live {
            return ServerResponse::LeftRoom;
        }
        let Some(i) = self.spect_find(room_id, spect, tok) else {
            self.unauthorized();
            return err(ERR_SPECT_NOT_FOUND);
        };
        if let Some(room) = self.rooms.get_mut(room_id) {
            let s = room.spect.specs.remove(i);
            // 3.7 N-HOSTDONUS (N-DONUS REV-1): a returned player that leaves its seat again on purpose ("Odadan çık"; a 3.6 app names
            // no reason) has left, as at its first leave; any other end of its view is a drop
            if let Some((slot, _)) = s.rejoin {
                // 3.7 N-CILA (KI-4): its session may have ended a moment before this request
                let drives = room.spect.driving.get(&s.idx) == Some(&s.token) || room.spect.drove.get(&s.idx) == Some(&s.token);
                if drives && end.map_or(true, |e| e == "gave_up" || e == "user") {
                    room.left.insert(slot);
                }
            }
            if let (Some((_, rr)), Some(tx)) = (s.ticket.as_ref(), self.relay.as_ref()) {
                let _ = tx.send(RelayCmd::RemoveSpectator { room: *rr, spect: s.idx });
            }
            if self.evlog.on {
                let rr = room.relay_room;
                let mut f: Vec<(&'static str, serde_json::Value)> = vec![("spect", s.idx.into()), ("why", "left".into())];
                if let Some(e) = end {
                    f.push(("end", e.into())); // 3.7 N-DONUS
                }
                if let Some((slot, _)) = s.rejoin {
                    f.push(("slot", slot.into()));
                }
                if s.take {
                    f.push(("take", true.into()));
                }
                self.evlog.push(Some(room_id), rr, "spect_leave", f);
            }
        }
        ServerResponse::LeftRoom
    }

    /// REJOIN-1: RejoinRoom (module doc). The answer is a returning station's registration (Spectating, with its new
    /// key in `rejoin`); its ticket comes with it while the match runs. Refusals: REJOIN_OFF (server or match without
    /// returns), REJOIN_ENDED (no such match any more), REJOIN_DENIED (not the seat's current key: counted as an
    /// unauthorised request), REJOIN_LIVE_SEAT (the seat's player is still live), SPECT_BUILD, SPECT_FULL.
    pub(super) fn rejoin_room(&mut self, room_id: &str, slot: u8, key: &str, watch: &str, peer_ip: IpAddr) -> ServerResponse {
        if !self.spect_store() || !self.cfg.rejoin {
            self.evlog.reject(None, None, "rejoin_off");
            return err(ERR_REJOIN_OFF);
        }
        if !watch_valid(watch) || key.len() != 32 {
            return err(ERR_REJOIN_DENIED);
        }
        if !self.rate_ok(false, peer_ip) {
            self.abuse.join_limited += 1;
            self.evlog.reject(None, None, "rejoin_rate");
            return err(super::ERR_JOIN_RATE);
        }
        let total = self.spect_total();
        let Some(room) = self.rooms.get_mut(room_id) else {
            self.evlog.reject(None, None, "rejoin_ended");
            return err(ERR_REJOIN_ENDED);
        };
        let rr = room.relay_room;
        let Some(cur) = room.spect.rejoin_keys.get(&slot).cloned() else {
            self.evlog.reject(Some(room_id), rr, "rejoin_ended");
            return err(ERR_REJOIN_ENDED);
        };
        if !ct_eq(key, &cur) {
            self.evlog.reject(Some(room_id), rr, "rejoin_denied");
            self.abuse.unauthorized += 1;
            return err(ERR_REJOIN_DENIED);
        }
        let (Some(rr), true, Some(mw)) = (rr, room.in_game, room.spect.match_watch.clone()) else {
            self.evlog.reject(Some(room_id), rr, "rejoin_ended");
            return err(ERR_REJOIN_ENDED);
        };
        if mw != watch {
            self.evlog.reject(Some(room_id), Some(rr), "rejoin_build");
            return err(ERR_SPECT_BUILD);
        }
        if !room.rejoin_seat_dropped(slot) {
            self.evlog.reject(Some(room_id), Some(rr), "rejoin_live_seat");
            return err(ERR_REJOIN_LIVE_SEAT);
        }
        let Some(aid) = room.rejoin_aid(slot) else {
            self.evlog.reject(Some(room_id), Some(rr), "rejoin_ended");
            return err(ERR_REJOIN_ENDED);
        };
        // an older returning station of this seat is replaced (its ticket goes; the relay ends its session and drive)
        let old = room.spect.specs.iter().position(|s| s.rejoin.map(|r| r.0) == Some(slot));
        let replacing = old.is_some() as usize;
        if room.spect.specs.len() - replacing >= SPECT_PER_ROOM {
            self.evlog.reject(Some(room_id), Some(rr), "spect_full");
            return err(ERR_SPECT_FULL);
        }
        if total - replacing >= SPECT_PER_SERVER {
            self.evlog.reject(Some(room_id), Some(rr), "spect_server_full");
            return err(ERR_SPECT_SERVER_FULL);
        }
        let idx = match old {
            Some(i) => room.spect.specs.remove(i).idx,
            None => (0..SPECT_PER_ROOM as u8).find(|i| !room.spect.specs.iter().any(|s| s.idx == *i)).unwrap_or(0),
        };
        // the key is spent: a new one for the next return
        room.spect.rejoin_keys.insert(slot, token());
        let name = room
            .players
            .iter()
            .find(|p| p.slot == slot)
            .map(|p| p.name.clone())
            .or_else(|| room.kicked_names.get(&slot).cloned())   // 3.6 KATIL-1: the kicked player keeps its name
            .unwrap_or_else(|| format!("Oyuncu{}", slot + 1));
        let t = Ticket::random();
        let mut sp = Spectator {
            idx,
            name,
            token: token(),
            watch: watch.to_string(),
            last_poll: Instant::now(),
            ticket: None,
            unwatchable: false,
            bound: false,
            rejoin: Some((slot, aid)),
            take: false,
            take_aid: None,
            peer: Some(peer_ip),
            rtt_ms: None,
            unnamed: false,
            seed: 0,
            seed_state: "",
            cast: false,
        };
        if let Some(tx) = self.relay.as_ref() {
            let _ = tx.send(RelayCmd::AddRejoiner { room: rr, spect: idx, ticket: t.clone(), aid });
            sp.ticket = Some((t, rr));
        }
        room.spect.specs.push(sp);
        room.spect.specs.sort_by_key(|s| s.idx);
        let i = room.spect.specs.iter().position(|s| s.idx == idx).unwrap_or(0);
        if self.evlog.on {
            self.evlog.push(Some(room_id), Some(rr), "rejoin", vec![("slot", slot.into()), ("aid", aid.into()), ("spect", idx.into())]);
        }
        room.spect_answer(i)
    }

    /// 3.6 D-KUCUK H-341: the registration of a returning station of `slot` that `tok` is the token of (a returning station has no
    /// lobby seat token, often not even a lobby member any more: this is its credential for its own seat's `SetBet`; never another
    /// seat, never a plain spectator).
    pub(super) fn rejoin_bettor(&self, room_id: &str, slot: u8, tok: &Option<String>) -> Option<usize> {
        let t = tok.as_deref()?;
        if !self.cfg.rejoin {
            return None;
        }
        let room = self.rooms.get(room_id)?;
        room.spect.specs.iter().position(|s| s.rejoin.map(|r| r.0) == Some(slot) && ct_eq(&s.token, t))
    }

    /// 3.6 D-KUCUK H-341: SetBet of a returning station (`i` = its registration, see [`Lobby::rejoin_bettor`]): the same rules as a seat's
    /// own pick; the answer is its registration's Spectating (the picks as it sees them), not a RoomState.
    pub(super) fn set_bet_returning(
        &mut self,
        room_id: &str,
        i: usize,
        slot: u8,
        value: Option<(u8, u8)>,
        rnd: u32,
        alive: Option<u8>,
        at: Option<u32>,
        changed: &std::cell::Cell<bool>,
    ) -> ServerResponse {
        let Some(room) = self.rooms.get_mut(room_id) else {
            return err("Oda bulunamadi.");
        };
        match room.bets_apply(slot, value, rnd, alive, at) {
            Err(e) => e,
            Ok(c) => {
                changed.set(c);
                room.spect_answer(i)
            }
        }
    }

    /// BOT-1 (`docs/v35/BOT-1.md`): `SpectateRoom mode "take"`: a newcomer for a computer player's seat of the running
    /// match. It is a returning-station-like registration (REJOIN-1's machinery: it rebuilds the match from the room's
    /// set stream like a spectator; `RelayCmd::AddRejoiner` with [`crate::spect_wire::TAKE_AID`]); at the live edge its
    /// TAKE_READY gets the lowest free computer seat at the relay, and the seat becomes a human one at the next round
    /// start on every station. Refusals: TAKE_OFF (the server's `--takeover off`, a player's app without `take`, a host
    /// statue, no running watchable match), TAKE_NONE (the parent reported no free computer seat), SPECT_BUILD,
    /// SPECT_FULL / SPECT_SERVER_FULL.
    fn take_room(&mut self, room_id: &str, player_name: &str, watch: &str, peer_ip: IpAddr) -> ServerResponse {
        if !self.cfg.takeover || !self.cfg.rejoin || !self.spect_store() {
            self.evlog.reject(None, None, "take_off");
            return err(ERR_TAKE_OFF);
        }
        if !watch_valid(watch) {
            return err(ERR_SPECT_BAD);
        }
        if !self.rate_ok(false, peer_ip) {
            self.abuse.join_limited += 1;
            self.evlog.reject(None, None, "take_rate");
            return err(super::ERR_JOIN_RATE);
        }
        let total = self.spect_total();
        let Some(room) = self.rooms.get_mut(room_id) else {
            self.evlog.reject(None, None, "spect_not_found");
            return err(ERR_SPECT_NOT_FOUND);
        };
        if !room.take_ok() {
            self.evlog.reject(Some(room_id), room.relay_room, "take_off");
            return err(ERR_TAKE_OFF);
        }
        let rr = room.relay_room.unwrap_or(0);
        if room.spect.match_watch.as_deref() != Some(watch) {
            self.evlog.reject(Some(room_id), Some(rr), "spect_build");
            return err(ERR_SPECT_BUILD);
        }
        if room.com_free() == Some(0) {
            self.evlog.reject(Some(room_id), Some(rr), "take_none");
            return err(ERR_TAKE_NONE);
        }
        if room.spect.specs.len() >= SPECT_PER_ROOM {
            self.evlog.reject(Some(room_id), Some(rr), "spect_full");
            return err(ERR_SPECT_FULL);
        }
        if total >= SPECT_PER_SERVER {
            self.evlog.reject(Some(room_id), Some(rr), "spect_server_full");
            return err(ERR_SPECT_SERVER_FULL);
        }
        let idx = (0..SPECT_PER_ROOM as u8).find(|i| !room.spect.specs.iter().any(|s| s.idx == *i)).unwrap_or(0);
        let name = clean_name(player_name);
        // 3.6 A-YERINE-GEC (H-119): renamed "Bomber<seat>" once the relay names its seat; 3.7 X-ODA (H-249): no number while it
        // waits (the spectator index is no seat: "Bomber1" read as somebody else's)
        let unnamed = name.is_empty();
        let name = if unnamed { "Bomber".to_string() } else { name };
        let t = Ticket::random();
        let mut sp = Spectator {
            idx,
            name: name.clone(),
            token: token(),
            watch: watch.to_string(),
            last_poll: Instant::now(),
            ticket: None,
            unwatchable: false,
            bound: false,
            rejoin: None,
            take: true,
            take_aid: None,
            peer: None,
            rtt_ms: None,
            unnamed,
            seed: 0,
            seed_state: "",
            cast: false,
        };
        if let Some(tx) = self.relay.as_ref() {
            let _ = tx.send(RelayCmd::AddRejoiner { room: rr, spect: idx, ticket: t.clone(), aid: crate::spect_wire::TAKE_AID });
            sp.ticket = Some((t, rr));
        }
        room.spect.specs.push(sp);
        room.spect.specs.sort_by_key(|s| s.idx);
        let i = room.spect.specs.iter().position(|s| s.idx == idx).unwrap_or(0);
        if self.evlog.on {
            self.evlog.push(Some(room_id), Some(rr), "take", vec![("spect", idx.into()), ("name", name.into())]);
        }
        room.spect_answer(i)
    }

    /// 3.7 X-GIRIS: the seats a newcomer may take in the running match now (the rule of the list's "takeover"); None = none.
    pub(super) fn take_seats(&self, lr: &LobbyRoom) -> Option<u8> {
        if !self.cfg.takeover || !self.cfg.rejoin || !self.spect_store() || !lr.take_ok() {
            return None;
        }
        lr.com_free().filter(|n| *n > 0)
    }

    /// BOT-1: `PollRoom.com` of the match parent (the running match's computer seats as its game shows them).
    pub(super) fn take_poll(&mut self, room_id: &str, slot: u8, ext: &RequestExt) {
        if !self.cfg.takeover {
            return;
        }
        if ext.com.is_none() && ext.free.is_none() {
            return;
        }
        let Some(room) = self.rooms.get_mut(room_id) else { return };
        let parent = room.match_parent.or_else(|| room.players.iter().find(|p| p.is_host).map(|p| p.slot));
        if room.in_game && parent == Some(slot) {
            if let Some(com) = ext.com {
                room.spect.com = Some(com);
            }
            if let Some(free) = ext.free {
                room.spect.free = Some(free); // GEC-1
            }
        }
    }

    /// The relay's SpectState (counts only: the registration lives on the lobby's poll, not on the UDP session).
    /// BOT-1: "takenN" = the newcomer's seat N is a human seat now.
    pub(super) fn spect_event(&mut self, rr: u32, spect: u8, state: &str) {
        for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(rr)) {
            // 3.7 N-DONUS (H-424): a returning station drives its seat (REJOIN_LIVE) until its session ends
            if state == crate::spect_wire::LIVE_STATE {
                if let Some((t, r)) = room.spect.specs.iter().find(|s| s.idx == spect).map(|s| (s.token.clone(), s.rejoin)) {
                    room.spect.driving.insert(spect, t);
                    // 3.7 N-HOSTDONUS (N-DONUS REV-1): the player is back: its old leave is over, a later drop is a drop
                    if let Some((slot, _)) = r {
                        room.left.remove(&slot);
                    }
                }
                continue;
            }
            if state == "gone" {
                if let Some(t) = room.spect.driving.remove(&spect) {
                    room.spect.drove.insert(spect, t); // 3.7 N-CILA (KI-4)
                }
            }
            if let Some(s) = room.spect.specs.iter_mut().find(|s| s.idx == spect) {
                // 3.6 DURUM-ROLE: the relay's word on a newcomer's state transfer
                if let Some(x) = state.strip_prefix("seed_") {
                    s.seed_state = lobby_seed::state_word(x);
                    continue;
                }
                if let Some(a) = state.strip_prefix("taken").and_then(|a| a.parse::<u8>().ok()).filter(|_| s.take) {
                    s.take_aid = Some(a & 7);
                    if s.unnamed {
                        s.name = format!("Bomber{}", (a & 7) + 1); // 3.6 A-YERINE-GEC (H-119): the seat's number, as the game shows it
                    }
                    // GEC-1 (BOT1-4 / MB5-1): the server's replay of this match names the seat (only while it records)
                    if self.cfg.replays.is_some() {
                        if let Some(tx) = self.relay.as_ref() {
                            let _ = tx.send(RelayCmd::TakerName { room: rr, aid: a & 7, name: s.name.clone() });
                        }
                    }
                    continue;
                }
                s.bound = state == "bound";
            }
        }
    }

    /// 3.6 A-YERINE-GEC (H-120): the relay's round trip of a driving spectator session (0 = no sample yet: forgotten).
    pub(super) fn spect_rtt(&mut self, rr: u32, spect: u8, rtt_ms: u32) {
        for room in self.rooms.values_mut().filter(|r| r.relay_room == Some(rr)) {
            if let Some(s) = room.spect.specs.iter_mut().find(|s| s.idx == spect) {
                s.rtt_ms = if rtt_ms > 0 { Some(rtt_ms) } else { None };
            }
        }
    }

    /// The spectator fields of a response (module doc): `features` + `watch` / `spectators` / `spectators_max` /
    /// `match_age_s` in the room list, `spectators` / `spectator_count` in a room's detail, the `SPECT_*` code of an
    /// error. Nothing at all while the server has spectators off, and nothing for a room that is not watchable.
    pub(super) fn extend_spect(&self, x: &mut ServerResponseExt) {
        if let ServerResponseExt::Error { message, code } = x {
            if let Some(c) = spect_code(message) {
                *code = Some(c.to_string());
            }
            return;
        }
        if !self.spect_store() {
            return;
        }
        // REJOIN-LAN: a LAN server shows no spectator field at all (its rooms are not watchable); only the return keys and the
        // "rejoin" feature of a room that sent a watch identity
        let watchers = self.spect_enabled();
        // REJOIN-1: the player's own return key in its own launch; a returning station's seat and key
        if self.cfg.rejoin {
            match x {
                ServerResponseExt::RoomState { room, launch: Some(l) } => {
                    if let Some(lr) = self.rooms.get(&room.room_id).filter(|r| r.in_game) {
                        l.rejoin = lr.spect.rejoin_keys.get(&l.l.assigned_slot).cloned();
                    }
                }
                ServerResponseExt::Spectating { room_id, spect, rejoin, voice, bets, .. } => {
                    if let Some(lr) = self.rooms.get(room_id.as_str()) {
                        // 3.6 D-KUCUK H-341: a returning station has no lobby seat to read the room from: the match's picks and the
                        // players' lobby slots (view.players order) ride on its registration's answers (`--bets on`)
                        if self.cfg.bets && lr.in_game && lr.spect.specs.iter().any(|s| s.idx == *spect && s.rejoin.is_some()) {
                            // (the returning station's own seat is usually NOT among them: the lobby dropped its member while it was away;
                            // `rejoin.slot` names it, its own picks are listed too)
                            let own = lr.spect.specs.iter().find(|s| s.idx == *spect).and_then(|s| s.rejoin).map(|r| r.0);
                            let slots: Vec<u8> = lr.players.iter().map(|p| p.slot).collect();
                            let list = lr.bets.iter().filter(|b| slots.contains(&b.slot) || Some(b.slot) == own).cloned().collect();
                            *bets = Some(RejoinBets { slots, list });
                        }
                        if let Some((slot, aid)) = lr.spect.specs.iter().find(|s| s.idx == *spect).and_then(|s| s.rejoin) {
                            let key = lr.spect.rejoin_keys.get(&slot).cloned().unwrap_or_default();
                            *rejoin = Some(RejoinInfo { slot, aid, key });
                        }
                        // RJ-SES: a returning station / a live newcomer without a lobby seat: its voice seat and key (only in
                        // its own answer, inside B2L/3, like a seat's voice key)
                        if let (Some((_, v)), Some(s)) =
                            (lr.spect_voice().into_iter().find(|(i, _)| i == spect), lr.spect.specs.iter().find(|s| s.idx == *spect))
                        {
                            *voice = Some(SpectVoice { slot: v, voice_key: super::voice_key_of(&lr.voice_secret, v, &s.token) });
                        }
                    }
                }
                _ => {}
            }
        }
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    let Some(lr) = self.rooms.get(&s.s.room_id) else { continue };
                    let Some(w) = lr.spect_watch() else { continue };
                    if watchers {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_SPECTATE.to_string());
                    }
                    if self.cfg.rejoin {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_REJOIN.to_string());
                    }
                    // BOT-1: a running match whose computer seats a newcomer may take (and how many are free)
                    // GEC-1: and its empty seats (`free_seats`, only when there is one; `com_seats` then counts the computer seats
                    // left after the empty ones)
                    if self.cfg.takeover && self.cfg.rejoin && lr.take_ok() {
                        if let Some((e, c)) = lr.seats_free().filter(|(e, c)| e + c > 0) {
                            s.features.get_or_insert_with(Vec::new).push(FEATURE_TAKEOVER.to_string());
                            s.com_seats = Some(c);
                            s.free_seats = Some(e).filter(|e| *e > 0);
                        }
                    }
                    // 3.6 DURUM-ROLE: the parent sends the round-start state: a newcomer may ask for it
                    if self.cfg.seed && lr.in_game && lr.spect.specs.iter().any(|x| x.seed == crate::seed_wire::seed_role::HOST) {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_SEED.to_string());
                    }
                    if !watchers {
                        continue;
                    }
                    s.watch = Some(w[..16].to_string());
                    s.spectators = Some(lr.spect.count() as u8);
                    s.spectators_max = Some(SPECT_PER_ROOM as u8);
                    s.match_age_s = if lr.in_game { lr.started.map(|t| t.elapsed().as_secs().min(u32::MAX as u64) as u32) } else { None };
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => {
                // BOT-1: the running match's newcomers for computer seats
                if self.cfg.takeover {
                    if let Some(lr) = self.rooms.get(&room.room_id).filter(|r| r.in_game) {
                        let t = lr.takers();
                        if !t.is_empty() {
                            room.takers = Some(t);
                        }
                    }
                }
                if !watchers {
                    return;
                }
                let Some(lr) = self.rooms.get(&room.room_id).filter(|r| r.spect_watch().is_some()) else { return };
                if !lr.in_game {
                    room.spectators = Some(lr.spect.specs.iter().filter(|s| !s.cast).map(|s| s.name.clone()).collect());
                }
                room.spectator_count = Some(lr.spect.count() as u8);
            }
            _ => {}
        }
    }
}

/// 3.6 DURUM-ROLE: the lobby side of the round-start state transfer (SeedHost, SeedPoll, JoinAnswer, `seed`).
#[path = "lobby_seed.rs"]
pub mod lobby_seed;

/// 3.7 P-LANCAST: watching a LAN room over the internet (CastHost on a LAN server; cast rooms on the dedicated server).
#[path = "lobby_cast.rs"]
pub mod lobby_cast;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::lobby::{voice_key_of, LobbyConfig};
    use crate::proto::wire::mode;
    use std::sync::{Arc, Mutex};

    const W: &str = "b12ecbfed8451c649b745864459e4404a222462011985154dba2778aad56e0b1";

    fn ip() -> IpAddr {
        "192.168.1.20".parse().unwrap()
    }

    fn lobby() -> (Lobby, Arc<Mutex<Vec<String>>>) {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "192.168.1.5".into());
        cfg.spectate = true;
        cfg.join_burst = 0.0;
        cfg.create_burst = 0.0;
        let log = Arc::new(Mutex::new(Vec::new()));
        let l2 = log.clone();
        let (tx, rx) = std::sync::mpsc::channel::<RelayCmd>();
        std::thread::spawn(move || {
            for c in rx {
                let s = match c {
                    RelayCmd::OpenRoom { reply, .. } => {
                        let _ = reply.send(7);
                        "open".to_string()
                    }
                    RelayCmd::CloseRoom(r) => format!("close {}", r),
                    RelayCmd::SetSpect { .. } => "setspect".to_string(),
                    RelayCmd::SetSpectSim { sim8, .. } => format!("setsim {}", crate::util::hex(&sim8)), // REPLAY-SIMID
                    RelayCmd::AddSpectator { spect, .. } => format!("add {}", spect),
                    RelayCmd::RemoveSpectator { spect, .. } => format!("remove {}", spect),
                    RelayCmd::AddRejoiner { spect, aid, .. } => format!("rejoin {} {}", spect, aid),
                    RelayCmd::TakerName { aid, name, .. } => format!("taker {} {}", aid, name),
                    _ => "other".to_string(),
                };
                l2.lock().unwrap().push(s);
            }
        });
        (Lobby::new(cfg, Some(tx)), log)
    }

    fn setup(l: &mut Lobby, n_spect: usize) -> (String, String, Vec<(u8, String)>) {
        let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
        let r = l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext,
            ip(),
        );
        let (room, tok) = match r {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let r = l.handle(ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None }, ip());
        assert!(matches!(r, ServerResponse::JoinedRoom { .. }));
        let mut specs = Vec::new();
        for k in 0..n_spect {
            match l.handle(
                ClientRequest::SpectateRoom { room_id: room.clone(), player_name: format!("S{}", k), client_build: None, net_proto: None, watch: W.into(), mode: "now".into() },
                ip(),
            ) {
                ServerResponse::Spectating { spect, spect_token, .. } => specs.push((spect, spect_token)),
                o => panic!("{:?}", o),
            }
        }
        (room, tok, specs)
    }

    fn start(l: &mut Lobby, room: &str, tok: &str) {
        let r = l.handle_ext(
            ClientRequest::StartGame { room_id: room.into(), slot: 0, player_token: Some(tok.into()) },
            RequestExt { engine: Some("jit-a64".into()), ..Default::default() },
            ip(),
        );
        assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
    }

    /// REPLAY-SIMID: the match parent's `sim` (CreateRoom / JoinRoom) goes to the relay right after SetSpect, its first 16 hex
    /// as sim8; a parent without one (or a malformed one) sends nothing more than before.
    #[test]
    fn the_parent_sim_follows_set_spect() {
        let sim = format!("{}{}", "ab".repeat(8), "0".repeat(48));
        for with in [false, true] {
            let (mut l, log) = lobby();
            let ext = RequestExt { watch: Some(W.into()), sim: with.then(|| sim.clone()), ..Default::default() };
            let r = l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext,
                ip(),
            );
            let (room, tok) = match r {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            let r = l.handle(ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None }, ip());
            assert!(matches!(r, ServerResponse::JoinedRoom { .. }));
            start(&mut l, &room, &tok);
            let mut lg = Vec::new();
            for _ in 0..200 {
                lg = log.lock().unwrap().clone();
                if lg.iter().any(|c| c == "setspect") && (!with || lg.iter().any(|c| c.starts_with("setsim"))) {
                    break;
                }
                std::thread::sleep(Duration::from_millis(5));
            }
            let i = lg.iter().position(|c| c == "setspect").expect("setspect");
            if with {
                assert_eq!(lg.get(i + 1).map(|s| s.as_str()), Some("setsim abababababababab"), "{:?}", lg);
            } else {
                assert!(!lg.iter().any(|c| c.starts_with("setsim")), "{:?}", lg);
            }
        }
    }

    /// START_TIMEOUT (90 s, a match nobody connected to) is undone exactly as without spectators; the spectators'
    /// tickets go with the relay room and they wait for the next start, which tickets them again.
    #[test]
    fn start_timeout_ignores_spectators_and_voids_their_tickets() {
        let mut seen = Vec::new();
        for n in [0usize, 8] {
            let (mut l, log) = lobby();
            let (room, tok, specs) = setup(&mut l, n);
            start(&mut l, &room, &tok);
            assert!(l.rooms[&room].in_game);
            // 89 s: still starting; 91 s: undone
            l.rooms.get_mut(&room).unwrap().started = Some(Instant::now() - Duration::from_secs(89));
            l.tick();
            assert!(l.rooms[&room].in_game, "89 s: not yet");
            l.rooms.get_mut(&room).unwrap().started = Some(Instant::now() - Duration::from_secs(91));
            l.tick();
            let r = &l.rooms[&room];
            assert!(!r.in_game && r.tickets.is_empty() && r.relay_room.is_none());
            assert_eq!(r.players.len(), 2);
            assert!(r.chat.iter().any(|c| c.contains("Oyun baslatilamadi")));
            for (spect, tk) in &specs {
                match l.poll_spectate(&room, *spect, tk) {
                    ServerResponse::Spectating { view, launch, .. } => assert!(view.state == "waiting" && launch.is_none()),
                    o => panic!("{:?}", o),
                }
            }
            // the room can start again; spectators get tickets for the new relay room
            start(&mut l, &room, &tok);
            std::thread::sleep(Duration::from_millis(30));
            let log = log.lock().unwrap().clone();
            // everything the relay saw that is not about spectators
            seen.push(log.iter().filter(|c| !c.starts_with("setspect") && !c.starts_with("add")).cloned().collect::<Vec<_>>());
            assert_eq!(log.iter().filter(|c| c.starts_with("add")).count(), 2 * n);
        }
        assert_eq!(seen[0], seen[1], "the relay saw the same non-spectator commands");
        assert!(seen[0].iter().any(|c| c == "close 7"));
    }

    /// 30 s without PollSpectate drops the registration (and the relay forgets its ticket); the players are untouched.
    #[test]
    fn a_silent_spectator_is_dropped_after_thirty_seconds() {
        let (mut l, log) = lobby();
        let (room, tok, specs) = setup(&mut l, 3);
        start(&mut l, &room, &tok);
        {
            let r = l.rooms.get_mut(&room).unwrap();
            r.spect.specs[0].last_poll = Instant::now() - Duration::from_secs(31);
            r.spect.specs[1].last_poll = Instant::now() - Duration::from_secs(29);
        }
        l.tick();
        assert_eq!(l.rooms[&room].spect.count(), 2);
        assert_eq!(l.rooms[&room].players.len(), 2);
        match l.poll_spectate(&room, specs[0].0, &specs[0].1) {
            ServerResponse::Error { message } => assert_eq!(message, ERR_SPECT_NOT_FOUND),
            o => panic!("{:?}", o),
        }
        assert!(matches!(l.poll_spectate(&room, specs[1].0, &specs[1].1), ServerResponse::Spectating { .. }));
        std::thread::sleep(Duration::from_millis(30));
        assert!(log.lock().unwrap().iter().any(|c| c == "remove 0"));
        // the dropped index is free again
        let r = l.handle(
            ClientRequest::SpectateRoom { room_id: room.clone(), player_name: "N".into(), client_build: None, net_proto: None, watch: W.into(), mode: "now".into() },
            ip(),
        );
        assert!(matches!(r, ServerResponse::Spectating { spect: 0, .. }), "{:?}", r);
    }

    /// BOT-1: `SpectateRoom mode "take"` needs `--takeover` (and `--rejoin`), a running watchable match whose every real
    /// player's app sent `take`, the match's watch, a free computer seat when the parent reported them; the newcomer gets a
    /// ticket at once (AddRejoiner with TAKE_AID); the room list shows "takeover" with the free seats once the parent
    /// reported them; "takenN" names the seat in the room's takers; the match end clears everything.
    #[test]
    fn take_room_rules_list_and_takers() {
        use crate::relay::RelayEvent;
        let (mut l, log) = lobby();
        l.cfg.rejoin = true;
        let ext = RequestExt { watch: Some(W.into()), take: true, ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext.clone(),
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        // Veli's app has no `take` yet
        let t1 = match l.handle_ext(
            ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None },
            RequestExt { watch: Some(W.into()), ..Default::default() },
            ip(),
        ) {
            ServerResponse::JoinedRoom { player_token, .. } => player_token.unwrap(),
            o => panic!("{:?}", o),
        };
        let take = |l: &mut Lobby, name: &str, w: &str| {
            l.handle(ClientRequest::SpectateRoom { room_id: room.clone(), player_name: name.into(), client_build: None, net_proto: None, watch: w.into(), mode: "take".into() }, ip())
        };
        let code = |l: &Lobby, r: ServerResponse| match l.extend(r) {
            ServerResponseExt::Error { code, .. } => code.unwrap_or_default(),
            o => format!("{:?}", o),
        };
        let list = |l: &mut Lobby| {
            let lr = l.handle(ClientRequest::ListRooms, ip());
            l.response_line(lr)
        };
        // no match yet / the server's flag off: TAKE_OFF, no feature
        let r = take(&mut l, "Yeni", W);
        assert_eq!(code(&l, r), TAKE_OFF);
        start(&mut l, &room, &t0);
        let r = take(&mut l, "Yeni", W);
        assert_eq!(code(&l, r), TAKE_OFF, "--takeover off");
        assert!(!list(&mut l).contains("takeover"));
        l.cfg.takeover = true;
        let r = take(&mut l, "Yeni", W);
        assert_eq!(code(&l, r), TAKE_OFF, "a player's app without take");
        l.rooms.get_mut(&room).unwrap().spect.set_take(1, true);
        assert!(!list(&mut l).contains("takeover"), "no feature before the parent reported its computer seats");
        // the parent reports 6 computer seats (aids 2..7); a client's report is ignored
        let poll = |l: &mut Lobby, slot: u8, tok: &str, com: u8| {
            l.handle_ext(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, RequestExt { com: Some(com), ..Default::default() }, ip())
        };
        poll(&mut l, 1, &t1, 0x00);
        assert!(!list(&mut l).contains("takeover"), "only the parent's report counts");
        poll(&mut l, 0, &t0, 0xFC);
        let line = list(&mut l);
        assert!(line.contains("\"takeover\"") && line.contains("\"com_seats\":6"), "{}", line);
        let r = take(&mut l, "Yeni", "0".repeat(64).as_str());
        assert_eq!(code(&l, r), SPECT_BUILD, "another build pin");
        let r0 = take(&mut l, "Yeni", W);
        let idx = match l.extend(r0) {
            ServerResponseExt::Spectating { spect, launch: Some(_), rejoin: None, .. } => spect,
            o => panic!("{:?}", o),
        };
        std::thread::sleep(Duration::from_millis(30));
        assert!(log.lock().unwrap().iter().any(|c| c == &format!("rejoin {} {}", idx, crate::spect_wire::TAKE_AID)));
        assert!(list(&mut l).contains("\"com_seats\":5"), "a waiting newcomer holds one seat");
        // the takers of the room state: waiting, then seat 2
        let takers = |l: &mut Lobby| {
            let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()) }, ip());
            match l.extend(r) {
                ServerResponseExt::RoomState { room, .. } => room.takers,
                o => panic!("{:?}", o),
            }
        };
        assert_eq!(takers(&mut l), Some(vec![Taker { name: "Yeni".into(), aid: None, done: false, rtt_ms: None, voice: None }]));
        l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: crate::spect_wire::TAKEN_STATE[2] });
        assert_eq!(takers(&mut l), Some(vec![Taker { name: "Yeni".into(), aid: Some(2), done: true, rtt_ms: None, voice: Some(2) }]));
        // 3.6 A-YERINE-GEC (H-120): the relay's round trip of its session goes into its entry; 0 forgets it; another room's is ignored
        l.on_relay_event(&RelayEvent::SpectRtt { room: 7, spect: idx, rtt_ms: 41 });
        l.on_relay_event(&RelayEvent::SpectRtt { room: 8, spect: idx, rtt_ms: 99 });
        assert_eq!(takers(&mut l), Some(vec![Taker { name: "Yeni".into(), aid: Some(2), done: true, rtt_ms: Some(41), voice: Some(2) }]));
        l.on_relay_event(&RelayEvent::SpectRtt { room: 7, spect: idx, rtt_ms: 0 });
        assert_eq!(takers(&mut l), Some(vec![Taker { name: "Yeni".into(), aid: Some(2), done: true, rtt_ms: None, voice: Some(2) }]));
        poll(&mut l, 0, &t0, 0xF8);
        assert!(list(&mut l).contains("\"com_seats\":5"));
        // 3.6 A-YERINE-GEC (H-119) / 3.7 X-ODA (H-249): a newcomer without a name is "Bomber" while it waits and "Bomber<seat+1>" (the
        // bomber the game shows) once the relay named its seat; a named newcomer keeps its name
        let r1 = take(&mut l, "  ", W);
        let idx1 = match l.extend(r1) {
            ServerResponseExt::Spectating { spect, .. } => spect,
            o => panic!("{:?}", o),
        };
        assert_ne!(idx1, idx);
        let unnamed = |l: &mut Lobby| takers(l).unwrap().into_iter().find(|t| t.name != "Yeni").unwrap();
        assert_eq!(unnamed(&mut l).name, "Bomber", "a waiting newcomer is not numbered (idx {})", idx1);
        l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx1, state: crate::spect_wire::TAKEN_STATE[5] });
        assert_eq!(unnamed(&mut l), Taker { name: "Bomber6".into(), aid: Some(5), done: true, rtt_ms: None, voice: Some(3) });
        assert!(takers(&mut l).unwrap().iter().any(|t| t.name == "Yeni"));
        // every seat gone: TAKE_NONE
        poll(&mut l, 0, &t0, 0x00);
        let r = take(&mut l, "Yeni2", W);
        assert_eq!(code(&l, r), TAKE_NONE);
        // the match ends: newcomers, the report and the takers go
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
        let r = &l.rooms[&room];
        assert!(r.spect.specs.iter().all(|s| !s.take) && r.spect.com.is_none());
    }

    /// GEC-1: the parent's `free` (empty seats) beside `com`: the room list shows `free_seats` (only while one is left)
    /// and `com_seats` counts the computer seats left after the empty ones; waiting newcomers hold empty seats first; a
    /// room with only empty seats is takeable; no seat of either kind = TAKE_NONE; a client's report is ignored; without
    /// `free` the line is BOT-1's byte for byte; the match end clears it.
    #[test]
    fn free_seats_count_first_and_list() {
        use crate::relay::RelayEvent;
        let (mut l, _log) = lobby();
        l.cfg.rejoin = true;
        l.cfg.takeover = true;
        let ext = RequestExt { watch: Some(W.into()), take: true, ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext.clone(),
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let t1 = match l.handle_ext(
            ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext.clone(),
            ip(),
        ) {
            ServerResponse::JoinedRoom { player_token, .. } => player_token.unwrap(),
            o => panic!("{:?}", o),
        };
        start(&mut l, &room, &t0);
        let take = |l: &mut Lobby, name: &str| {
            let r = l.handle(ClientRequest::SpectateRoom { room_id: room.clone(), player_name: name.into(), client_build: None, net_proto: None, watch: W.into(), mode: "take".into() }, ip());
            l.extend(r)
        };
        let list = |l: &mut Lobby| {
            let lr = l.handle(ClientRequest::ListRooms, ip());
            l.response_line(lr)
        };
        let poll = |l: &mut Lobby, slot: u8, tok: &str, com: Option<u8>, free: Option<u8>| {
            l.handle_ext(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, RequestExt { com, free, ..Default::default() }, ip())
        };
        // the parent's com alone: BOT-1's line (no free_seats)
        poll(&mut l, 0, &t0, Some(0x0C), None);
        let bot1 = list(&mut l);
        assert!(bot1.contains("\"com_seats\":2") && !bot1.contains("free_seats"), "{}", bot1);
        poll(&mut l, 0, &t0, Some(0x0C), Some(0x00));
        assert_eq!(list(&mut l), bot1, "free 0 = BOT-1's line byte for byte");
        // a client's free is ignored
        poll(&mut l, 1, &t1, None, Some(0xF0));
        assert_eq!(list(&mut l), bot1);
        // 2 computer seats (2, 3) and 4 empty ones (4..7)
        poll(&mut l, 0, &t0, Some(0x0C), Some(0xF0));
        let line = list(&mut l);
        assert!(line.contains("\"com_seats\":2,\"free_seats\":4"), "{}", line);
        // three newcomers wait: they hold three empty seats
        let mut idx = Vec::new();
        for n in ["A", "B", "C"] {
            match take(&mut l, n) {
                ServerResponseExt::Spectating { spect, launch: Some(_), .. } => idx.push(spect),
                o => panic!("{:?}", o),
            }
        }
        assert!(list(&mut l).contains("\"com_seats\":2,\"free_seats\":1"));
        // the relay gave seats 4, 5, 6: the parent's report then names only 7 empty (after the round start)
        for (k, a) in [4usize, 5, 6].iter().enumerate() {
            l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx[k], state: crate::spect_wire::TAKEN_STATE[*a] });
        }
        poll(&mut l, 0, &t0, Some(0x0C), Some(0x80));
        assert!(list(&mut l).contains("\"com_seats\":2,\"free_seats\":1"));
        // two more: one empty, then one computer seat; then the empty seat is gone from the list
        for n in ["D", "E"] {
            assert!(matches!(take(&mut l, n), ServerResponseExt::Spectating { .. }));
        }
        let line = list(&mut l);
        assert!(line.contains("\"com_seats\":1") && !line.contains("free_seats"), "{}", line);
        // only empty seats and no computer seat: still takeable
        poll(&mut l, 0, &t0, Some(0x00), Some(0x80));
        l.rooms.get_mut(&room).unwrap().spect.specs.retain(|s| !(s.take && s.take_aid.is_none()));
        let line = list(&mut l);
        assert!(line.contains("\"takeover\"") && line.contains("\"com_seats\":0,\"free_seats\":1"), "{}", line);
        // nothing left of either kind: TAKE_NONE, no feature
        poll(&mut l, 0, &t0, Some(0x00), Some(0x00));
        assert!(!list(&mut l).contains("takeover"));
        match take(&mut l, "F") {
            ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(TAKE_NONE)),
            o => panic!("{:?}", o),
        }
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
        assert!(l.rooms[&room].spect.free.is_none());
    }

    /// REJOIN-1: the return keys go only into each player's own launch, only with `--rejoin on`; RejoinRoom needs the
    /// seat's current key and a dropped seat; the key is spent by every use; a newer return replaces the older; the match
    /// end takes keys and returning stations away.
    #[test]
    fn rejoin_keys_are_per_seat_single_use_and_end_with_the_match() {
        use crate::relay::RelayEvent;
        for on in [false, true] {
            let (mut l, log) = lobby();
            l.cfg.rejoin = on;
            let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
            let (room, t0) = match l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            let t1 = match l.handle_ext(
                ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext,
                ip(),
            ) {
                ServerResponse::JoinedRoom { player_token, .. } => player_token.unwrap(),
                o => panic!("{:?}", o),
            };
            start(&mut l, &room, &t0);
            let launch_key = |l: &mut Lobby, slot: u8, tok: &str| -> Option<String> {
                let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, ip());
                match l.extend(r) {
                    ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin,
                    o => panic!("{:?}", o),
                }
            };
            let k0 = launch_key(&mut l, 0, &t0);
            let k1 = launch_key(&mut l, 1, &t1);
            let rejoin = |l: &mut Lobby, slot: u8, key: &str| l.handle(
                ClientRequest::RejoinRoom { room_id: room.clone(), slot, rejoin_key: key.into(), watch: W.into(), client_build: None, net_proto: None },
                ip(),
            );
            let code = |l: &Lobby, r: ServerResponse| match l.extend(r) {
                ServerResponseExt::Error { code, .. } => code.unwrap_or_default(),
                o => format!("{:?}", o),
            };
            if !on {
                assert!(k0.is_none() && k1.is_none(), "no key without --rejoin");
                let r = rejoin(&mut l, 1, "00112233445566778899aabbccddeeff");
                assert_eq!(code(&l, r), REJOIN_OFF);
                let lr = l.handle(ClientRequest::ListRooms, ip());
                let line = l.response_line(lr);
                assert!(!line.contains("rejoin"), "{}", line);
                continue;
            }
            let (k0, k1) = (k0.unwrap(), k1.unwrap());
            assert!(k0.len() == 32 && k1.len() == 32 && k0 != k1, "one key per seat");
            let lr = l.handle(ClientRequest::ListRooms, ip());
            assert!(l.response_line(lr).contains("\"rejoin\""));
            // the seat is live: refused; another seat's key, a malformed one: refused
            let r = rejoin(&mut l, 1, &k1);
            assert_eq!(code(&l, r), REJOIN_LIVE_SEAT);
            l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
            let r = rejoin(&mut l, 1, &k0);
            assert_eq!(code(&l, r), REJOIN_DENIED, "slot 0's key does not open slot 1");
            let r = rejoin(&mut l, 1, "short");
            assert_eq!(code(&l, r), REJOIN_DENIED);
            let before = l.abuse.unauthorized;
            // the right key: a returning station of seat (slot 1, aid 1) with the NEXT key
            let r0 = rejoin(&mut l, 1, &k1);
            let r = l.extend(r0);
            let (idx, k1b) = match r {
                ServerResponseExt::Spectating { spect, launch: Some(_), rejoin: Some(x), .. } => {
                    assert_eq!((x.slot, x.aid), (1, 1));
                    (spect, x.key)
                }
                o => panic!("{:?}", o),
            };
            assert!(k1b.len() == 32 && k1b != k1, "the key is spent");
            assert_eq!(l.abuse.unauthorized, before);
            // the spent key again (a replay, a stolen copy): refused
            let r = rejoin(&mut l, 1, &k1);
            assert_eq!(code(&l, r), REJOIN_DENIED);
            // the new key: the newer return replaces the older (same index, a new key again)
            let r0 = rejoin(&mut l, 1, &k1b);
            let r = l.extend(r0);
            let k1c = match r {
                ServerResponseExt::Spectating { spect, rejoin: Some(x), .. } => {
                    assert_eq!(spect, idx, "the seat's returning station is replaced, not doubled");
                    x.key
                }
                o => panic!("{:?}", o),
            };
            assert_eq!(l.rooms[&room].spect.count(), 1);
            // 3.7 N-DONUS (H-424): the seat's row stays "gone" while the returning station catches up; once the relay gives it the
            // seat back (REJOIN_LIVE: SpectState "live") the row is connected with the driving session's round trip; its session's
            // end makes it "gone" again (the relay's member state never changed)
            let row = |l: &Lobby| l.rooms[&room].detail(false).players.iter().find(|p| p.slot == 1).map(|p| (p.net_state.clone(), p.rtt_ms));
            assert_eq!(row(&l), Some((Some("gone".to_string()), Some(0))));
            l.on_relay_event(&RelayEvent::SpectRtt { room: 7, spect: idx, rtt_ms: 37 });
            assert_eq!(row(&l), Some((Some("gone".to_string()), Some(0))), "catching up: not playing yet");
            l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: crate::spect_wire::LIVE_STATE });
            assert_eq!(row(&l), Some((Some("connected".to_string()), Some(37))));
            assert!(l.rooms[&room].spect.specs.iter().any(|s| s.idx == idx), "'live' is not a registration state");
            l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: "gone" });
            assert_eq!(row(&l), Some((Some("gone".to_string()), Some(0))));
            assert!(l.rooms[&room].rejoin_seat_dropped(1), "the seat can be returned to again");
            // the launch of the player (if it still polls) carries the current key
            assert_eq!(launch_key(&mut l, 1, &t1).as_deref(), Some(k1c.as_str()));
            std::thread::sleep(Duration::from_millis(30));
            let lg = log.lock().unwrap().clone();
            assert_eq!(lg.iter().filter(|c| c.as_str() == "rejoin 0 1").count(), 2, "{:?}", lg);
            // the match ends: keys and returning stations go
            l.on_relay_event(&RelayEvent::RoomEmpty(7));
            let r = rejoin(&mut l, 1, &k1c);
            assert_eq!(code(&l, r), REJOIN_ENDED);
            assert_eq!(l.rooms[&room].spect.count(), 0);
        }
    }

    /// 3.7 N-HOSTDONUS (N-DONUS REV-1): the reason of a player's FIRST departure ("left" = its own BYE) ends with its return: a
    /// drop after it reads as a drop; a second leave on purpose is "left" again (a 3.6 app names no reason: a leave).
    #[test]
    fn a_returned_players_second_departure_has_its_own_reason() {
        use crate::relay::RelayEvent;
        // how the return ends: None = its session drops, else LeaveSpectate with this `end`
        let cases = [(None, false), (Some(Some("link")), false), (Some(Some("diverged_rec@9")), false), (Some(Some("gave_up")), true), (Some(Some("user")), true), (Some(None), true)];
        // 3.7 N-CILA (KI-4): `gone_first` = the session's end reaches the lobby before the LeaveSpectate (its BYE is one datagram)
        let cases = cases.into_iter().flat_map(|(h, w)| [(h, w, false), (h, w, true)]);
        for (how, want_left, gone_first) in cases {
            let (mut l, _log) = lobby();
            l.cfg.rejoin = true;
            let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
            let (room, t0) = match l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            l.handle_ext(
                ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext,
                ip(),
            );
            start(&mut l, &room, &t0);
            l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
            l.on_relay_event(&RelayEvent::MemberLeft { room: 7, slot: 1 });
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
            let says_left = |l: &mut Lobby| {
                let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
                l.response_line(r).contains("\"gone_why\":\"left\"")
            };
            assert!(says_left(&mut l));
            let key = l.rooms[&room].spect.rejoin_keys[&1].clone();
            let (idx, tok) = match l.handle(ClientRequest::RejoinRoom { room_id: room.clone(), slot: 1, rejoin_key: key, watch: W.into(), client_build: None, net_proto: None }, ip()) {
                ServerResponse::Spectating { spect, spect_token, .. } => (spect, spect_token),
                o => panic!("{:?}", o),
            };
            assert!(says_left(&mut l), "catching up: still the first leave");
            l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: crate::spect_wire::LIVE_STATE });
            assert!(!says_left(&mut l), "it plays");
            match how {
                None => l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: "gone" }),
                Some(end) => {
                    if gone_first {
                        l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: idx, state: "gone" });
                    }
                    let ext = RequestExt { end: end.map(|e| e.to_string()), ..Default::default() };
                    l.handle_ext(ClientRequest::LeaveSpectate { room_id: room.clone(), spect: idx, spect_token: tok }, ext, ip());
                }
            }
            assert_eq!(says_left(&mut l), want_left, "{how:?} gone_first {gone_first}");
        }
    }

    /// 3.7 N-DONUS: `LeaveSpectate.end` (the app's reason for ending a view or a return) reads through request_ext with the
    /// end_code rule; a malformed one is absent; the request itself still parses (a 3.6 server ignores the field).
    #[test]
    fn leave_spectate_carries_the_end_reason() {
        use crate::proto::lobby::{request_ext, ClientRequest, END_CODE_MAX};
        let line = |e: &str| format!(r#"{{"LeaveSpectate":{{"room_id":"ODA-001","spect":3,"spect_token":"t","end":{e}}}}}"#);
        assert_eq!(request_ext(&line("\"diverged_rec@100038\"")).end.as_deref(), Some("diverged_rec@100038"));
        for bad in ["\"\"", "\"Diverged\"", "\"a b\"", "7", "null", "\"a\\n\""] {
            assert_eq!(request_ext(&line(bad)).end, None, "{bad}");
        }
        assert_eq!(request_ext(&line(&format!("\"{}\"", "a".repeat(END_CODE_MAX)))).end.map(|e| e.len()), Some(END_CODE_MAX));
        assert_eq!(request_ext(&line(&format!("\"{}\"", "a".repeat(END_CODE_MAX + 1)))).end, None);
        let r: ClientRequest = serde_json::from_str(&line("\"closed\"")).unwrap();
        assert!(matches!(r, ClientRequest::LeaveSpectate { spect: 3, .. }));
        assert_eq!(request_ext(r#"{"PollSpectate":{"room_id":"ODA-001","spect":3,"spect_token":"t","end":"closed"}}"#).end, None);
    }

    /// 3.6 D-KUCUK H-341: a returning station has no lobby seat, so its registration carries the match's picks (`Spectating.bets`:
    /// the players' lobby slots in `view.players` order and the list) and its own seat's SetBet is taken with the registration's
    /// token (answer: Spectating). Only that seat, only that token (a plain spectator's, another seat's and a wrong one are refused
    /// as unauthorised), only while the match runs and with the rules of a seat's pick (O-035 lock); without `--bets` nothing.
    #[test]
    fn a_returning_station_sees_and_places_its_seats_bets() {
        use crate::relay::RelayEvent;
        for bets_on in [false, true] {
            let (mut l, _log) = lobby();
            l.cfg.rejoin = true;
            l.cfg.bets = bets_on;
            let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
            let (room, t0) = match l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            let mut toks = vec![t0.clone()];
            for n in ["Veli", "Ayse"] {
                match l.handle_ext(
                    ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: None },
                    ext.clone(),
                    ip(),
                ) {
                    ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
                    o => panic!("{:?}", o),
                }
            }
            start(&mut l, &room, &t0);
            let key = |l: &mut Lobby, slot: u8| -> String {
                let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(toks[slot as usize].clone()) }, ip());
                match l.extend(r) {
                    ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin.unwrap(),
                    o => panic!("{:?}", o),
                }
            };
            let (k1, k2) = (key(&mut l, 1), key(&mut l, 2));
            l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 2, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
            for s in [1u8, 2] {
                l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: s, state: "gone", rtt_ms: 0 });
            }
            // a live player (slot 0) picks first, through the seat's own request, with the plain player token
            let bet = |slot: u8, tok: &str, pick: Option<u8>, pts: Option<u8>, at: Option<u32>| ClientRequest::SetBet {
                room_id: room.clone(),
                slot,
                player_token: Some(tok.into()),
                pick,
                pts,
                rnd: Some(256),
                alive: None,
                at,
            };
            let r0 = l.handle(bet(0, &t0, Some(2), Some(5), None), ip());
            assert_eq!(matches!(l.extend(r0), ServerResponseExt::RoomState { .. }), bets_on);
            // slot 1 returns; slot 2 stays away
            let rj = |l: &mut Lobby, slot: u8, k: &str| l.handle(
                ClientRequest::RejoinRoom { room_id: room.clone(), slot, rejoin_key: k.into(), watch: W.into(), client_build: None, net_proto: None },
                ip(),
            );
            let r1 = rj(&mut l, 1, &k1);
            let (idx, tok1, players_len) = match l.extend(r1) {
                ServerResponseExt::Spectating { spect, spect_token, bets, view, .. } => {
                    if !bets_on {
                        assert!(bets.is_none(), "no field without --bets");
                    } else {
                        let b = bets.expect("a returning station sees the picks");
                        assert_eq!(b.slots, vec![0, 1, 2], "the players' lobby slots, in view.players order");
                        assert_eq!(b.list.iter().map(|x| (x.slot, x.pick, x.pts, x.rnd)).collect::<Vec<_>>(), vec![(0, 2, 5, 256)]);
                    }
                    (spect, spect_token, view.players.len())
                }
                o => panic!("{:?}", o),
            };
            assert_eq!(players_len, 3);
            let line = {
                let r = rj(&mut l, 2, &k2);
                l.response_line(r)
            };
            assert_eq!(line.contains("\"bets\""), bets_on, "{}", line);
            // a plain spectator never carries the field
            let r = l.handle(
                ClientRequest::SpectateRoom { room_id: room.clone(), player_name: "Gozcu".into(), client_build: None, net_proto: None, watch: W.into(), mode: "now".into() },
                ip(),
            );
            let (sidx, stok) = match l.extend(r) {
                ServerResponseExt::Spectating { spect, spect_token, bets, .. } => {
                    assert!(bets.is_none(), "only a returning station");
                    (spect, spect_token)
                }
                o => panic!("{:?}", o),
            };
            let _ = sidx;
            let unauth = l.abuse.unauthorized;
            // its own seat's pick: refused without --bets, else taken and answered with Spectating that lists it
            let r = l.handle(bet(1, &tok1, Some(0), Some(4), None), ip());
            if !bets_on {
                assert!(matches!(l.extend(r), ServerResponseExt::Error { .. }));
                continue;
            }
            match l.extend(r) {
                ServerResponseExt::Spectating { spect, bets: Some(b), .. } => {
                    assert_eq!(spect, idx);
                    assert_eq!(b.list.iter().map(|x| (x.slot, x.pick, x.pts)).collect::<Vec<_>>(), vec![(0, 2, 5), (1, 0, 4)]);
                }
                o => panic!("{:?}", o),
            }
            assert_eq!(l.abuse.unauthorized, unauth);
            // a live player sees it in its own room state, in the order the picks were made
            let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, ip());
            match l.extend(r) {
                ServerResponseExt::RoomState { room, .. } => assert_eq!(room.bets.unwrap().iter().map(|b| (b.slot, b.pick)).collect::<Vec<_>>(), vec![(0, 2), (1, 0)]),
                o => panic!("{:?}", o),
            }
            // the 3.6 lock applies as for a seat: a change while 4 or more are alive is taken; once the sender sees 3 or fewer alive
            // (`alive`, with `at`) another pick and the withdrawal are refused, the same pick again is a no-op
            let r = l.handle(bet(1, &tok1, Some(2), Some(4), Some(100)), ip());
            assert!(matches!(l.extend(r), ServerResponseExt::Spectating { .. }), "a change with 4 alive is taken");
            let locked = |pick: Option<u8>, pts: Option<u8>| {
                let mut q = bet(1, &tok1, pick, pts, Some(110));
                if let ClientRequest::SetBet { alive, .. } = &mut q {
                    *alive = Some(0b0000_0111);
                }
                q
            };
            let r = l.handle(locked(Some(0), Some(3)), ip());
            assert!(matches!(l.extend(r), ServerResponseExt::Error { .. }), "locked: another pick");
            let r = l.handle(locked(None, None), ip());
            assert!(matches!(l.extend(r), ServerResponseExt::Error { .. }), "locked: the withdrawal");
            let r = l.handle(locked(Some(2), Some(4)), ip());
            assert!(matches!(l.extend(r), ServerResponseExt::Spectating { .. }), "the same pick again is no error");
            // the registration of slot 1 cannot bet for another seat; another token cannot bet for slot 1
            for (slot, tok) in [(2u8, &tok1), (0u8, &tok1), (1u8, &stok), (1u8, &toks[2])] {
                let before = l.abuse.unauthorized;
                let r = l.handle(bet(slot, tok, Some(0), Some(4), None), ip());
                match l.extend(r) {
                    ServerResponseExt::Error { message, .. } => assert_eq!(message, "Yetkisiz istek."),
                    o => panic!("{:?}", o),
                }
                assert_eq!(l.abuse.unauthorized, before + 1);
            }
            // the lobby drops the member that was away (a returning station has no lobby seat): the picks still come with its
            // registration's answers (its own seat listed, though not among `slots`) and its SetBet still works
            l.rooms.get_mut(room.as_str()).unwrap().players.retain(|p| p.slot != 1);
            let mut again = bet(1, &tok1, Some(2), Some(4), None);
            if let ClientRequest::SetBet { alive, .. } = &mut again {
                *alive = Some(0b0000_1111);
            }
            let r = l.handle(again, ip());
            match l.extend(r) {
                ServerResponseExt::Spectating { bets: Some(b), view, .. } => {
                    assert_eq!(b.slots, vec![0, 2], "the dropped member is not among the players");
                    assert_eq!(view.players.len(), 2);
                    assert!(b.list.iter().any(|x| x.slot == 1 && x.pick == 2), "its own pick is listed: {:?}", b.list);
                }
                o => panic!("{:?}", o),
            }
            // the match ends: the registration goes, so does the credential
            l.on_relay_event(&RelayEvent::RoomEmpty(7));
            let r = l.handle(bet(1, &tok1, Some(0), Some(4), None), ip());
            assert!(matches!(l.extend(r), ServerResponseExt::Error { .. }));
        }
    }

    /// 3.5 KATIL-35 (owner, 2 Dec 2026; relaxes SEC-8B's ruling 191): the kick that does NOT ban (kicks 1 and 2 of an address)
    /// keeps the seat's return key, so the kicked app is offered the way back to the running match (REJOIN-1, like a seat that
    /// dropped); the ban kick (the KICK_BAN_AT-th) drops it (REJOIN_ENDED), and the banned address is refused by the room.
    #[test]
    fn a_kicked_seat_keeps_its_return_key_until_the_ban_kick() {
        use crate::relay::RelayEvent;
        for banned in [false, true] {
            let (mut l, _log) = lobby();
            l.cfg.rejoin = true;
            let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
            let (room, t0) = match l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            let mut toks = vec![];
            for n in ["Veli", "Can"] {
                match l.handle_ext(
                    ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: None },
                    ext.clone(),
                    ip(),
                ) {
                    ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
                    o => panic!("{:?}", o),
                }
            }
            start(&mut l, &room, &t0);
            let launch_key = |l: &mut Lobby, slot: u8, tok: &str| -> String {
                let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, ip());
                match l.extend(r) {
                    ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin.unwrap(),
                    o => panic!("{:?}", o),
                }
            };
            let k1 = launch_key(&mut l, 1, &toks[0]);
            let k2 = launch_key(&mut l, 2, &toks[1]);
            if banned {
                // this address was kicked twice from this room before: the next kick is the ban kick
                let key = crate::util::limit_key(ip());
                l.rooms.get_mut(&room).unwrap().kick_count.push((key, crate::lobby::lobby_private::KICK_BAN_AT - 1));
            }
            // the host kicks seat 1 mid-match; the match goes on
            let r = l.handle(ClientRequest::KickPlayer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), target: 1 }, ip());
            assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
            l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 2, state: "gone", rtt_ms: 0 });
            let rejoin = |l: &mut Lobby, slot: u8, key: &str| {
                let r = l.handle(
                    ClientRequest::RejoinRoom { room_id: room.clone(), slot, rejoin_key: key.into(), watch: W.into(), client_build: None, net_proto: None },
                    ip(),
                );
                l.extend(r)
            };
            if banned {
                // the ban kick drops the return key: nothing to return to
                match rejoin(&mut l, 1, &k1) {
                    ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(REJOIN_ENDED)),
                    o => panic!("{:?}", o),
                }
                assert!(!l.rooms[&room].spect.rejoin_keys.contains_key(&1));
            } else {
                // kick 1 or 2: the seat's key still opens the way back (the kicked app presses "Oyuna dön")
                assert!(matches!(rejoin(&mut l, 1, &k1), ServerResponseExt::Spectating { rejoin: Some(_), .. }));
            }
            // the other dropped seat is not kicked: its key still works
            assert!(matches!(rejoin(&mut l, 2, &k2), ServerResponseExt::Spectating { rejoin: Some(_), .. }));
        }
    }

    /// 3.6 KATIL-1: a player the host kicked from a running match who came back ("Oyuna dön") is listed in the room's players again (the
    /// host can kick it again); the second kick ends its registration (its token is told KICKED, the next key still opens a return),
    /// the third kick is the room ban (KICK_BANNED, the key is gone, the address is refused) - all counted per source address.
    #[test]
    fn a_returned_kicked_player_can_be_kicked_again_and_the_third_kick_bans() {
        use crate::lobby::lobby_private::{ERR_KICKED, ERR_KICK_BANNED};
        use crate::relay::RelayEvent;
        let (mut l, _log) = lobby();
        l.cfg.rejoin = true;
        let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext.clone(),
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let mut toks = vec![];
        for n in ["Veli", "Can"] {
            match l.handle_ext(
                ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
                o => panic!("{:?}", o),
            }
        }
        start(&mut l, &room, &t0);
        let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(toks[0].clone()) }, ip());
        let mut key = match l.extend(r) {
            ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin.unwrap(),
            o => panic!("{:?}", o),
        };
        l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
        let kick = |l: &mut Lobby| l.handle(ClientRequest::KickPlayer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), target: 1 }, ip());
        let mut seen_tokens: Vec<(u8, String)> = vec![];
        for n in 1..=3u8 {
            // the kick (the seat is a member the first time, the returning station afterwards)
            let r = kick(&mut l);
            assert!(matches!(r, ServerResponse::RoomState { .. }), "kick {n}: {:?}", r);
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
            if n > 1 {
                // the returned station's registration is gone and its token is told KICKED (or KICK_BANNED for the ban kick)
                let (idx, tok) = seen_tokens.last().cloned().unwrap();
                let want = if n == 3 { ERR_KICK_BANNED } else { ERR_KICKED };
                match l.handle(ClientRequest::PollSpectate { room_id: room.clone(), spect: idx, spect_token: tok }, ip()) {
                    ServerResponse::Error { message } => assert_eq!(message, want, "kick {n}"),
                    o => panic!("kick {n}: {:?}", o),
                }
                assert!(l.rooms[&room].rejoiner_of(1).is_none(), "kick {n}");
            }
            if n == 3 {
                // the ban kick: the key is dropped (REJOIN_ENDED) and the address is refused by the room
                let r = l.handle(
                    ClientRequest::RejoinRoom { room_id: room.clone(), slot: 1, rejoin_key: key.clone(), watch: W.into(), client_build: None, net_proto: None },
                    ip(),
                );
                match l.extend(r) {
                    ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(REJOIN_ENDED)),
                    o => panic!("{:?}", o),
                }
                break;
            }
            // "Oyuna dön": the station returns on its key; the room lists the seat again, with the name it had
            let r = l.handle(
                ClientRequest::RejoinRoom { room_id: room.clone(), slot: 1, rejoin_key: key.clone(), watch: W.into(), client_build: None, net_proto: None },
                ip(),
            );
            match l.extend(r) {
                ServerResponseExt::Spectating { spect, spect_token, rejoin: Some(ri), .. } => {
                    seen_tokens.push((spect, spect_token));
                    key = ri.key;
                }
                o => panic!("kick {n}: {:?}", o),
            }
            let listed = l.rooms[&room].detail(false).players.iter().any(|p| p.slot == 1 && p.name == "Veli" && !p.is_host);
            assert!(listed, "after return {n}: the returned seat is listed with its name");
        }
    }

    /// RJ-SES: a returning station whose seat left the room (kicked) and a newcomer whose seat is live get a voice seat of
    /// their own: in their own Spectating answer (slot + the voice key of their registration token) and in the voice
    /// directory; a plain spectator and a newcomer that is not live yet get none; a returning station whose app still holds
    /// its lobby seat gets none (its seat's voice key works); the match end removes them from the directory.
    #[test]
    fn rj_ses_returners_and_live_newcomers_speak_on_their_own_voice_seat() {
        use crate::relay::RelayEvent;
        use crate::voice::hub::VoiceCmd;
        let (mut l, _log) = lobby();
        l.cfg.rejoin = true;
        l.cfg.takeover = true;
        let (vtx, vrx) = std::sync::mpsc::channel::<VoiceCmd>();
        l.set_voice(vtx);
        let ext = RequestExt { watch: Some(W.into()), take: true, ..Default::default() };
        let (room, t0) = match l.handle_ext(
            ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
            ext.clone(),
            ip(),
        ) {
            ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
            o => panic!("{:?}", o),
        };
        let mut toks = vec![];
        for n in ["Veli", "Can"] {
            match l.handle_ext(
                ClientRequest::JoinRoom { room_id: room.clone(), player_name: n.into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { player_token, .. } => toks.push(player_token.unwrap()),
                o => panic!("{:?}", o),
            }
        }
        let plain = match l.handle(
            ClientRequest::SpectateRoom { room_id: room.clone(), player_name: "Izl".into(), client_build: None, net_proto: None, watch: W.into(), mode: "now".into() },
            ip(),
        ) {
            ServerResponse::Spectating { spect, spect_token, .. } => (spect, spect_token),
            o => panic!("{:?}", o),
        };
        start(&mut l, &room, &t0);
        let poll_key = |l: &mut Lobby, slot: u8, tok: &str| -> String {
            let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, ip());
            match l.extend(r) {
                ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin.unwrap(),
                o => panic!("{:?}", o),
            }
        };
        let k1 = poll_key(&mut l, 1, &toks[0]);
        let k2 = poll_key(&mut l, 2, &toks[1]);
        l.handle_ext(ClientRequest::PollRoom { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()) }, RequestExt { com: Some(0xF8), ..Default::default() }, ip());
        // seat 1 is kicked (it leaves `players`), seat 2 only drops (its app keeps polling: it stays seated)
        let r = l.handle(ClientRequest::KickPlayer { room_id: room.clone(), slot: 0, player_token: Some(t0.clone()), target: 1 }, ip());
        assert!(matches!(r, ServerResponse::RoomState { .. }), "{:?}", r);
        l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 2, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
        l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 2, state: "gone", rtt_ms: 0 });
        let rejoin = |l: &mut Lobby, slot: u8, key: &str| {
            let r = l.handle(
                ClientRequest::RejoinRoom { room_id: room.clone(), slot, rejoin_key: key.into(), watch: W.into(), client_build: None, net_proto: None },
                ip(),
            );
            l.extend(r)
        };
        let secret = l.rooms[&room].voice_secret;
        let (i1, v1) = match rejoin(&mut l, 1, &k1) {
            ServerResponseExt::Spectating { spect, spect_token, rejoin: Some(_), voice: Some(v), .. } => {
                assert_eq!(v.slot, 1, "the kicked seat speaks on its own slot");
                assert_eq!(v.voice_key, voice_key_of(&secret, 1, &spect_token), "the key of its own registration token");
                (spect, v)
            }
            o => panic!("{:?}", o),
        };
        match rejoin(&mut l, 2, &k2) {
            ServerResponseExt::Spectating { rejoin: Some(_), voice: None, .. } => {}
            o => panic!("a returner that still holds its lobby seat has that seat's voice key: {:?}", o),
        }
        // a plain spectator: no voice seat
        let r = l.poll_spectate(&room, plain.0, &plain.1);
        assert!(matches!(l.extend(r), ServerResponseExt::Spectating { voice: None, .. }));
        // a newcomer: none while it catches up, its own once the relay named its seat
        let r = l.handle(ClientRequest::SpectateRoom { room_id: room.clone(), player_name: "Yeni".into(), client_build: None, net_proto: None, watch: W.into(), mode: "take".into() }, ip());
        let (ni, ntok) = match l.extend(r) {
            ServerResponseExt::Spectating { spect, spect_token, voice: None, .. } => (spect, spect_token),
            o => panic!("{:?}", o),
        };
        l.on_relay_event(&RelayEvent::SpectState { room: 7, spect: ni, state: crate::spect_wire::TAKEN_STATE[3] });
        let r = l.poll_spectate(&room, ni, &ntok);
        let nv = match l.extend(r) {
            ServerResponseExt::Spectating { voice: Some(v), .. } => v,
            o => panic!("{:?}", o),
        };
        // slots 0..2 had players (and return keys): the newcomer takes slot 3
        assert_eq!(nv.slot, 3);
        assert_eq!(nv.voice_key, voice_key_of(&secret, 3, &ntok));
        l.tick();
        let mut last = None;
        while let Ok(c) = vrx.try_recv() {
            if let VoiceCmd::Room { members, .. } = c {
                last = Some(members);
            }
        }
        let m = last.expect("a voice directory");
        assert!(m.contains(&(1, v1.voice_key.clone())) && m.contains(&(3, nv.voice_key.clone())), "{:?}", m);
        assert_eq!(m.iter().map(|(s, _)| *s).collect::<Vec<_>>(), vec![0, 1, 2, 3], "one entry per slot");
        let _ = i1;
        // the match ends: the returning station and the newcomer leave the directory
        l.on_relay_event(&RelayEvent::RoomEmpty(7));
        l.tick();
        let mut last = None;
        while let Ok(c) = vrx.try_recv() {
            if let VoiceCmd::Room { members, .. } = c {
                last = Some(members);
            }
        }
        let m = last.expect("a voice directory after the match");
        assert!(m.iter().all(|(s, _)| *s != 1 && *s != 3), "{:?}", m);
    }

    /// REJOIN-LAN: a LAN server with `--rejoin on` (and no `--spectate` of its own: blt2-server turns the store on) gives
    /// return keys and takes RejoinRoom like the dedicated one, but its rooms are never watchable: SpectateRoom answers
    /// SPECT_OFF, the room list carries the "rejoin" feature and no spectator field, and the room detail none either.
    /// Without `--rejoin` a LAN server is byte-for-byte what it was (no key, RejoinRoom = REJOIN_OFF).
    #[test]
    fn lan_rejoin_gives_keys_but_never_spectators() {
        use crate::relay::RelayEvent;
        for (spectate, rejoin) in [(true, true), (true, false), (false, false)] {
            let (mut l, log) = lobby();
            l.cfg.mode = mode::LAN;
            l.cfg.spectate = spectate;
            l.cfg.rejoin = rejoin;
            let ext = RequestExt { watch: Some(W.into()), ..Default::default() };
            let (room, t0) = match l.handle_ext(
                ClientRequest::CreateRoom { room_name: "Oda".into(), player_name: "Ali".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext.clone(),
                ip(),
            ) {
                ServerResponse::JoinedRoom { room, player_token, .. } => (room.room_id, player_token.unwrap()),
                o => panic!("{:?}", o),
            };
            let t1 = match l.handle_ext(
                ClientRequest::JoinRoom { room_id: room.clone(), player_name: "Veli".into(), client_ip_override: None, client_build: None, net_proto: None },
                ext,
                ip(),
            ) {
                ServerResponse::JoinedRoom { player_token, .. } => player_token.unwrap(),
                o => panic!("{:?}", o),
            };
            let r = l.handle(
                ClientRequest::SpectateRoom { room_id: room.clone(), player_name: "S".into(), client_build: None, net_proto: None, watch: W.into(), mode: "now".into() },
                ip(),
            );
            match l.extend(r) {
                ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(SPECT_OFF), "a LAN room is never watchable"),
                o => panic!("{:?}", o),
            }
            start(&mut l, &room, &t0);
            let rjn = rejoin && spectate;
            let launch_key = |l: &mut Lobby, slot: u8, tok: &str| -> Option<String> {
                let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot, player_token: Some(tok.into()) }, ip());
                match l.extend(r) {
                    ServerResponseExt::RoomState { launch: Some(x), .. } => x.rejoin,
                    o => panic!("{:?}", o),
                }
            };
            let (k0, k1) = (launch_key(&mut l, 0, &t0), launch_key(&mut l, 1, &t1));
            let lr = l.handle(ClientRequest::ListRooms, ip());
            let line = l.response_line(lr);
            assert!(!line.contains("spectate") && !line.contains("\"watch\"") && !line.contains("spectators"), "{}", line);
            let rejoin_req = |l: &mut Lobby, slot: u8, key: &str| l.handle(
                ClientRequest::RejoinRoom { room_id: room.clone(), slot, rejoin_key: key.into(), watch: W.into(), client_build: None, net_proto: None },
                ip(),
            );
            if !rjn {
                assert!(k0.is_none() && k1.is_none(), "no key without --rejoin on a LAN server");
                assert!(!line.contains("rejoin"), "{}", line);
                let r = rejoin_req(&mut l, 1, "00112233445566778899aabbccddeeff");
                match l.extend(r) {
                    ServerResponseExt::Error { code, .. } => assert_eq!(code.as_deref(), Some(REJOIN_OFF)),
                    o => panic!("{:?}", o),
                }
                continue;
            }
            let (k0, k1) = (k0.unwrap(), k1.unwrap());
            assert!(k0.len() == 32 && k1.len() == 32 && k0 != k1);
            assert!(line.contains("\"rejoin\""), "{}", line);
            l.on_relay_event(&RelayEvent::SeatMap { room: 7, aids: [0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF] });
            l.on_relay_event(&RelayEvent::MemberState { room: 7, slot: 1, state: "gone", rtt_ms: 0 });
            let r0 = rejoin_req(&mut l, 1, &k1);
            let (idx, stok) = match &r0 {
                ServerResponse::Spectating { spect, spect_token, .. } => (*spect, spect_token.clone()),
                o => panic!("{:?}", o),
            };
            match l.extend(r0) {
                ServerResponseExt::Spectating { launch: Some(_), rejoin: Some(x), .. } => assert_eq!((x.slot, x.aid), (1, 1)),
                o => panic!("{:?}", o),
            }
            // the returning station polls its registration (every second) and leaves it: both work on a LAN server
            assert!(matches!(l.poll_spectate(&room, idx, &stok), ServerResponse::Spectating { .. }));
            assert!(matches!(l.poll_spectate(&room, idx, "00000000000000000000000000000000"), ServerResponse::Error { .. }));
            std::thread::sleep(Duration::from_millis(30));
            let lg = log.lock().unwrap().clone();
            assert!(lg.iter().any(|c| c == "setspect") && lg.iter().any(|c| c == "rejoin 0 1"), "{:?}", lg);
            // the room detail shows no spectator field on a LAN server
            let r = l.handle(ClientRequest::PollRoom { room_id: room.clone(), slot: 1, player_token: Some(t1.clone()) }, ip());
            let line = l.response_line(r);
            assert!(!line.contains("spectator"), "{}", line);
        }
    }
}
