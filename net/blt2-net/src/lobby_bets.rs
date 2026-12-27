//! v3.1 B13 Oluler Bahsi, the lobby side (docs/v31/w1_BAHIS.md; PLAN §8.1
//! rulings 101-102, backlog B13).
//!
//! A player who is dead in the round picks who wins it. The picks travel
//! through the lobby (a child module of `lobby`, like `lobby_lcap`):
//! - request [`ClientRequest::SetBet`] from a seated real player while a
//!   match runs: `pick` (the DS aid), `pts` (the players alive when it picked,
//!   1..=8), `rnd` (the app's round key). The last pick for the same `rnd`
//!   wins; no `pick` withdraws it. The server does not judge the pick, the
//!   points or the round: every app computes the result from its own
//!   emulated RAM, and nothing real is at stake;
//! - response field `RoomDetailExt.bets` ([`BetWire`], in the order the
//!   picks were made) in every JoinedRoom / RoomState of a room whose match
//!   runs, `[]` when nobody picked: that is also how an app learns that the
//!   server takes bets;
//! - per slot the two newest rounds are kept (a slow poller still sees the
//!   round that just ended when the next round's first pick arrives); a
//!   leaving player's picks go with it (and its virtual seats' picks);
//! - v3.1 BAHIS2: a V22 party guest (a virtual seat of the sender's device) bets
//!   for ITS seat: `slot` = the virtual seat, `player_token` = the OWNER's
//!   token (a virtual seat has none of its own). Another device's token, or a
//!   real seat of another player, is refused as before (Yetkisiz istek); the list is cleared when a match
//!   starts, ends or fails to start;
//! - v3.1 BAHIS2 (ruling 115a): `SetBet.alive` (the seats the sender sees alive) lets the server refuse a new pick or a
//!   withdrawal from a slot whose stored pick for that round is not alive ([`ERR_BETS_OUT`]); the pick stays listed and
//!   scores 0 (a dead player cannot win). A request without `alive` is judged as before;
//! - 3.6 D-KAHIN (O-035, the owner's rule of 5 Dec 2026): `SetBet.at` (the pick's game tick of the round on the
//!   sender's game) is stored and listed with the pick ([`BetWire::at`]): every app judges the 5-second rule (a pick
//!   made in the last 300 game ticks before the round's decision scores 0) from that number and the decision tick its
//!   own tracker read, so every app agrees. A request that carries `at` also gets the LOCK: while a pick of that slot
//!   for `rnd` is stored and it was made with 3 or fewer alive (`pts` <= [`BET_LOCK_ALIVE`]) or the sender sees 3 or
//!   fewer alive (`alive`), the pick can neither be changed nor withdrawn ([`ERR_BETS_BAD`]; the same pick again is a
//!   no-op). A first pick at 3 or fewer alive is taken (one vote, locked at once). A request without `at` (a 3.5 app) is
//!   judged as before, so a 3.5 room on this server behaves as on a 3.5 server;
//! - behind [`LobbyConfig::bets`] (blt2-server `--bets on|off`, default on;
//!   the config default is off, so every earlier transcript is unchanged).

use super::*;

/// rounds kept per slot
pub const BET_ROUNDS_PER_SLOT: usize = 2;
/// 3.6 D-KAHIN: with this many players alive or fewer a stored pick is locked (app20/ui/bahis.h kBahisLockAlive)
pub const BET_LOCK_ALIVE: u32 = 3;

pub const ERR_BETS_OFF: &str = "Bahis bu sunucuda kapali.";
pub const ERR_BETS_NO_MATCH: &str = "Bahis sadece mac suruyorken yapilir.";
pub const ERR_BETS_BAD: &str = "Gecersiz bahis.";
pub const ERR_BETS_OUT: &str = "Seciminiz elendi; bu turda yeniden secilemez.";

impl LobbyRoom {
    /// A slot's pick for `rnd` replaced (`Some((pick, pts))`) or withdrawn
    /// (`None`); the oldest round of a slot beyond [`BET_ROUNDS_PER_SLOT`]
    /// goes. Returns whether the list changed.
    pub(super) fn bets_put(&mut self, slot: u8, rnd: u32, v: Option<(u8, u8)>, at: Option<u32>) -> bool {
        let before = self.bets.clone();
        self.bets.retain(|b| !(b.slot == slot && b.rnd == rnd));
        if let Some((pick, pts)) = v {
            self.bets.push(BetWire { slot, pick, pts, rnd, at });
            while self.bets.iter().filter(|b| b.slot == slot).count() > BET_ROUNDS_PER_SLOT {
                if let Some(i) = self.bets.iter().position(|b| b.slot == slot) {
                    self.bets.remove(i);
                }
            }
        }
        self.bets != before
    }

    /// A leaving player's picks.
    pub(super) fn bets_forget(&mut self, slot: u8) {
        self.bets.retain(|b| b.slot != slot);
    }

    /// The room side of SetBet, the same for a seat's own request and a returning station's (3.6 D-KUCUK H-341): the refusals
    /// (no match, ruling 115a, the O-035 lock) or `Ok(changed)` after the pick is stored.
    pub(super) fn bets_apply(&mut self, slot: u8, value: Option<(u8, u8)>, rnd: u32, alive: Option<u8>, at: Option<u32>) -> Result<bool, ServerResponse> {
        if !self.in_game {
            return Err(err(ERR_BETS_NO_MATCH));
        }
        // v3.1 BAHIS2 (ruling 115a): the pick of this round is dead -> the bet is lost, no new pick and no withdrawal
        if let (Some(mask), Some(b)) = (alive, self.bets.iter().find(|b| b.slot == slot && b.rnd == rnd)) {
            if b.pick < 8 && (mask >> b.pick) & 1 == 0 {
                return Err(err(ERR_BETS_OUT));
            }
        }
        // 3.6 D-KAHIN (O-035): a 3.6 request (`at`) meets the lock: one vote that cannot change once 3 or fewer are alive
        if at.is_some() {
            if let Some(b) = self.bets.iter().find(|b| b.slot == slot && b.rnd == rnd) {
                let locked = u32::from(b.pts) <= BET_LOCK_ALIVE || alive.is_some_and(|m| m.count_ones() <= BET_LOCK_ALIVE);
                if locked {
                    // the same pick again (a resent request) changes nothing and is no error
                    return if value == Some((b.pick, b.pts)) { Ok(false) } else { Err(err(ERR_BETS_BAD)) };
                }
            }
        }
        Ok(self.bets_put(slot, rnd, value, at))
    }
}

impl Lobby {
    /// SetBet: see the module doc.
    pub(super) fn set_bet(
        &mut self,
        room_id: &str,
        slot: u8,
        tok: &Option<String>,
        pick: Option<u8>,
        pts: Option<u8>,
        rnd: Option<u32>,
        alive: Option<u8>,
        at: Option<u32>,
        _peer_ip: IpAddr,
    ) -> ServerResponse {
        if !self.cfg.bets {
            return err(ERR_BETS_OFF);
        }
        let value = match (pick, pts) {
            (Some(p), Some(q)) if p < 8 && (1..=8).contains(&q) => Some((p, q)),
            (None, _) => None,
            _ => return err(ERR_BETS_BAD),
        };
        let Some(rnd) = rnd else {
            return err(ERR_BETS_BAD);
        };
        let changed = std::cell::Cell::new(false);
        let ch = &changed;
        // 3.6 D-KUCUK H-341: a returning station has no lobby seat token: its registration's token bets for its own seat
        let resp = if let Some(i) = self.rejoin_bettor(room_id, slot, tok) {
            self.set_bet_returning(room_id, i, slot, value, rnd, alive, at, ch)
        } else {
            // v3.1 BAHIS2: a guest on the bettor's device (a virtual seat) bets for its own seat with the owner's token
            self.slot_op_as(room_id, slot, tok, true, move |room, slot, _| match room.bets_apply(slot, value, rnd, alive, at) {
                Err(e) => Some(e),
                Ok(c) => {
                    ch.set(c);
                    None
                }
            })
        };
        if changed.get() && self.evlog.on {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            let mut f = vec![
                ("slot", slot.into()),
                ("pick", pick.map_or(serde_json::Value::Null, |p| p.into())),
                ("pts", pts.map_or(serde_json::Value::Null, |p| p.into())),
                ("rnd", rnd.into()),
            ];
            if let Some(t) = at {   // 3.6 D-KAHIN: the pick's tick and the alive mask it was judged with (gates check the lock)
                f.push(("at", t.into()));
                f.push(("alive", alive.map_or(serde_json::Value::Null, |m| m.into())));
            }
            self.evlog.push(Some(room_id), rr, "bet", f);
        }
        resp
    }

    /// `bets` of a response: the running match's picks, `[]` when none.
    pub(super) fn extend_bets(&self, x: &mut ServerResponseExt) {
        if !self.cfg.bets {
            return;
        }
        let room = match x {
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => room,
            _ => return,
        };
        let Some(lr) = self.rooms.get(&room.room_id).filter(|r| r.in_game) else {
            return;
        };
        let seated: Vec<u8> = room.players.iter().map(|p| p.p.slot).collect();
        room.bets = Some(lr.bets.iter().filter(|b| seated.contains(&b.slot)).cloned().collect());
    }
}
