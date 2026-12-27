//! 3.7 W-LIDER (rulings 328-331; docs/v37/W-LIDER.md): the leaderboard, the lobby side (a child module of `lobby`, like `lobby_bets`).
//!
//! Who a player is: the device id (`stats_store::dev_id` of the statistics key the app sends in its CreateRoom / JoinRoom `dev`; only on
//! a dedicated server started with `--stats on`) and the name. A Party guest is a row of its own under the OWNER's device (ruling 331:
//! guests follow the host device's toggle). The device's toggle (`stats`, and `StatsReport.on` while a match runs) decides whether its
//! players are stored at all; a join with the toggle off hides the device's rows.
//!
//! What a game is worth: nothing a single station says. Every station of the match sends its karne of a finished game
//! ([`ClientRequest::StatsReport`]: the karne's numbers by seat, no names); the server counts the game once, when at least two stations
//! and more than half of the match's stations still in it sent the same numbers (3.7 X-MASTER, ruling 348 (b): the match's stations
//! are the real seats that got a ticket at StartGame; a station that left the match before The Result (K1: its relay session is
//! "gone", or it left the room) and sent no card is no longer one of them, so the stations that played on can still count the game).
//! The Kâhin points are filled by each app's UI from the lobby's bet list, so they are kept out of that comparison: a seat's Kâhin
//! points are the value most of the agreeing stations sent (ties: the smaller). A game with one human station (348 (a)) is never
//! counted; a game whose stations disagree is not counted either (the server has no emulator to settle it) and writes one
//! `stats_disagree` event (348 (c): counts and seat numbers only). Seats the lobby cannot name (computer seats: no lobby slot plays that DS aid) are never
//! stored; neither are the seats of devices without a key, with the toggle off, or that joined the match later (no StartGame ticket).
//!
//! The win (ruling 329 "wins"): the seats with the most rounds won in the game (at least one) win it; a game of draws has no winner.

use super::*;
use crate::stats_store::{GameEntry, StatsStore};
use std::collections::{BTreeMap, BTreeSet};

pub const ERR_STATS_OFF: &str = "Bu sunucuda liderlik tablosu yok.";
pub const ERR_STATS_BAD: &str = "Gecersiz istatistik istegi.";
pub const ERR_STATS_LIMIT: &str = "Cok fazla istek; biraz sonra tekrar dene.";
pub const ERR_STATS_BUSY: &str = "Sunucu mesgul; biraz sonra tekrar dene.";

/// Games of one match whose votes are kept (the newest ones; an older game's late vote is dropped).
pub const GAMES_KEPT: usize = 4;
/// A seat number at most (the karne's counters are u16 / u32; a game never comes near).
pub const SEAT_VALUE_MAX: u32 = 1_000_000;
/// Rounds of one game at most.
pub const ROUNDS_MAX: u32 = 1000;
/// The index of the Kâhin points / the rounds won in a seat row ([`STATS_SEAT_COLS`]).
pub const SEAT_KAHIN: usize = 13;
pub const SEAT_ROUNDS: usize = 0;

/// A seat's device as its join said it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SeatDev {
    pub dev: String,
    pub label: String,
    pub on: bool,
}

/// The leaderboard state of one room.
#[derive(Clone, Debug, Default)]
pub struct RoomStats {
    /// slot -> the device of the real player in it (only seats whose join carried a valid key)
    pub seats: HashMap<u8, SeatDev>,
    /// the running match: the real seats that got a ticket at StartGame
    pub members: BTreeSet<u8>,
    /// the running match: slot -> (name, owner slot for a Party guest) at StartGame
    pub names: HashMap<u8, (String, Option<u8>)>,
    /// game serial -> the votes (slot, scorecard) in arrival order
    pub votes: BTreeMap<u32, Vec<(u8, StatsResult)>>,
    /// games of this match already counted (or settled as not countable)
    pub counted: BTreeSet<u32>,
}

impl RoomStats {
    /// StartGame: the match's stations and players.
    pub fn start(&mut self, players: &[LobbyPlayer], party: &lobby_party::RoomParty) {
        self.end();
        for p in players {
            let owner = party.owner_of(p.slot);
            if owner.is_none() {
                self.members.insert(p.slot);
            }
            self.names.insert(p.slot, (p.name.clone(), owner));
        }
    }

    /// The match ended or failed to start.
    pub fn end(&mut self) {
        self.members.clear();
        self.names.clear();
        self.votes.clear();
        self.counted.clear();
    }
}

/// A scorecard within its bounds.
pub fn result_ok(r: &StatsResult) -> bool {
    let n = r.n as usize;
    (2..=8).contains(&n)
        && r.game >= 1
        && r.rounds >= 1
        && r.rounds <= ROUNDS_MAX
        && r.seats.len() == n
        && r.seats.iter().all(|s| s.len() == STATS_SEAT_COLS.len() && s.iter().all(|v| *v <= SEAT_VALUE_MAX) && s[SEAT_ROUNDS] <= r.rounds)
        && r.seats.iter().map(|s| s[SEAT_ROUNDS]).sum::<u32>() <= r.rounds.saturating_mul(8)
}

/// The scorecard the stations compare: the Kâhin points left out (the UI's, see the module doc).
fn canonical(r: &StatsResult) -> StatsResult {
    let mut c = r.clone();
    for s in c.seats.iter_mut() {
        s[SEAT_KAHIN] = 0;
    }
    c
}

/// Ruling 348 (b): the stations a game's majority is taken over: the match's stations (`members`) that are still in the match
/// (`present`) or that sent a card for the game (a station that sent its card and left afterwards still counts, with its vote).
pub fn stations(votes: &[(u8, StatsResult)], members: &BTreeSet<u8>, present: &BTreeSet<u8>) -> BTreeSet<u8> {
    members.iter().copied().filter(|m| present.contains(m) || votes.iter().any(|(s, _)| s == m)).collect()
}

/// The scorecard a majority of `members` stations sent for one game: the agreeing card with each seat's Kâhin points the most common
/// value among the agreeing stations (ties: the smaller). None: no majority (yet). `members` is the set of [`stations`].
pub fn majority(votes: &[(u8, StatsResult)], members: &BTreeSet<u8>) -> Option<StatsResult> {
    let n = members.len();
    let mut groups: Vec<(StatsResult, Vec<&StatsResult>)> = Vec::new();
    for (slot, r) in votes {
        if !members.contains(slot) {
            continue;
        }
        let c = canonical(r);
        match groups.iter_mut().find(|(k, _)| *k == c) {
            Some((_, v)) => v.push(r),
            None => groups.push((c, vec![r])),
        }
    }
    let (mut card, agree) = groups.into_iter().find(|(_, v)| v.len() >= 2 && v.len() * 2 > n)?;
    for (s, row) in card.seats.iter_mut().enumerate() {
        let mut count: BTreeMap<u32, usize> = BTreeMap::new();
        for r in &agree {
            *count.entry(r.seats[s][SEAT_KAHIN]).or_insert(0) += 1;
        }
        // the most common value; BTreeMap order makes the smaller one win a tie
        let mut best = (0u32, 0usize);
        for (v, c) in count {
            if c > best.1 {
                best = (v, c);
            }
        }
        row[SEAT_KAHIN] = best.0;
    }
    Some(card)
}

/// A disagreeing game (ruling 348 (c)): what the `stats_disagree` event says. Counts and seat numbers only, never a name.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Disagree {
    pub game: u32,
    /// the stations the majority was taken over ([`stations`])
    pub stations: usize,
    /// the cards they sent
    pub votes: usize,
    /// the lobby slots of the stations by the card they sent, the biggest group first (ties: the lower slot)
    pub groups: Vec<Vec<u8>>,
}

impl Disagree {
    /// `0,2/1`: the groups' slots, a group's slots by `,`, the groups by `/`.
    pub fn groups_text(&self) -> String {
        self.groups.iter().map(|g| g.iter().map(|s| s.to_string()).collect::<Vec<_>>().join(",")).collect::<Vec<_>>().join("/")
    }
}

/// What the server does with one game's votes now.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Verdict {
    /// no majority yet, but the stations that have not sent their card can still make one
    Wait,
    /// counted: the majority's card
    Count(StatsResult),
    /// no majority can come any more and at least two stations sent cards: not counted, one `stats_disagree` event
    Disagree(Disagree),
    /// no majority can come any more with fewer than two cards (one human station, ruling 348 (a)): not counted, no event
    Single,
}

/// Ruling 348: the verdict on one game's `votes`, the match's stations being `members` of whom `present` are still in the match.
pub fn verdict(game: u32, votes: &[(u8, StatsResult)], members: &BTreeSet<u8>, present: &BTreeSet<u8>) -> Verdict {
    let st = stations(votes, members, present);
    if let Some(card) = majority(votes, &st) {
        return Verdict::Count(card);
    }
    let mut groups: Vec<(StatsResult, Vec<u8>)> = Vec::new();
    for (slot, r) in votes.iter().filter(|(s, _)| st.contains(s)) {
        let c = canonical(r);
        match groups.iter_mut().find(|(k, _)| *k == c) {
            Some((_, v)) => v.push(*slot),
            None => groups.push((c, vec![*slot])),
        }
    }
    let voted: usize = groups.iter().map(|(_, v)| v.len()).sum();
    let waiting = st.len() - voted;
    let best = groups.iter().map(|(_, v)| v.len()).max().unwrap_or(0);
    // the biggest group with every station still to send joining it: can it still reach "at least 2 and more than half"?
    if best + waiting >= 2 && (best + waiting) * 2 > st.len() {
        return Verdict::Wait;
    }
    if voted < 2 {
        return Verdict::Single;
    }
    let mut g: Vec<Vec<u8>> = groups.into_iter().map(|(_, mut v)| {
        v.sort_unstable();
        v
    }).collect();
    g.sort_by(|a, b| b.len().cmp(&a.len()).then(a.cmp(b)));
    Verdict::Disagree(Disagree { game, stations: st.len(), votes: voted, groups: g })
}

/// A settled game of [`settle`].
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Settled {
    /// counted: the rows stored
    Counted(usize),
    Disagree(Disagree),
}

/// Ruling 348: settles every game of the running match whose verdict is in (counted, disagreeing or single); the stations still in
/// the match are the real seats of `room.players` whose relay session is not "gone". Called on every card and whenever a station
/// leaves the match (its session "gone"), so a game the leavers held up is settled by their leaving.
pub(super) fn settle(store: &Arc<StatsStore>, room: &mut LobbyRoom) -> Vec<Settled> {
    if !room.in_game || room.stats.votes.is_empty() {
        return Vec::new();
    }
    let present: BTreeSet<u8> = room
        .players
        .iter()
        .map(|p| p.slot)
        .filter(|s| room.net.get(s).map_or(true, |(st, _)| st != "gone"))
        .collect();
    let mut out = Vec::new();
    let games: Vec<u32> = room.stats.votes.keys().copied().collect();
    for game in games {
        let v = verdict(game, &room.stats.votes[&game], &room.stats.members, &present);
        if v == Verdict::Wait {
            continue;
        }
        room.stats.counted.insert(game);
        room.stats.votes.remove(&game);
        match v {
            Verdict::Count(card) => {
                let e = entries(&card, &room.stats, &room.aids);
                if !e.is_empty() {
                    store.count_game(&e, crate::stats_store::unix_now_s());
                }
                out.push(Settled::Counted(e.len()));
            }
            Verdict::Disagree(d) => out.push(Settled::Disagree(d)),
            Verdict::Single | Verdict::Wait => {}
        }
    }
    out
}

/// The event log lines of settled games: `stats_counted` (rows) and `stats_disagree` (counts and seat numbers, never a name).
pub(super) fn log_settled(evlog: &mut crate::evlog::LobbyLog, room_id: &str, rr: Option<u32>, settled: Vec<Settled>) {
    if !evlog.on {
        return;
    }
    for s in settled {
        match s {
            Settled::Counted(rows) => evlog.push(Some(room_id), rr, "stats_counted", vec![("rows", rows.into())]),
            Settled::Disagree(d) => {
                let f = vec![
                    ("game", d.game.into()),
                    ("stations", d.stations.into()),
                    ("votes", d.votes.into()),
                    ("groups", d.groups_text().into()),
                ];
                evlog.push(Some(room_id), rr, "stats_disagree", f);
            }
        }
    }
}

/// The players of a counted game: every seat the lobby can name (`aids`: slot -> DS aid) whose device sent a key and has its toggle
/// on. A Party guest is stored under its owner's device.
pub fn entries(card: &StatsResult, rs: &RoomStats, aids: &HashMap<u8, u8>) -> Vec<GameEntry> {
    let best = card.seats.iter().map(|s| s[SEAT_ROUNDS]).max().unwrap_or(0);
    let mut out = Vec::new();
    for (seat, row) in card.seats.iter().enumerate() {
        // the lobby slot that played this DS aid (one at most: the latched map moves an aid to its newest slot)
        let Some(slot) = aids.iter().find(|(_, a)| **a as usize == seat).map(|(s, _)| *s) else {
            continue; // a computer seat
        };
        let Some((name, owner)) = rs.names.get(&slot) else {
            continue; // not a player of this match's start
        };
        let dev_slot = owner.unwrap_or(slot);
        if owner.is_none() && !rs.members.contains(&slot) {
            continue;
        }
        let Some(d) = rs.seats.get(&dev_slot).filter(|d| d.on) else {
            continue; // no key, or the toggle is off
        };
        out.push(GameEntry {
            dev: d.dev.clone(),
            label: d.label.clone(),
            name: name.clone(),
            guest: owner.is_some(),
            win: best > 0 && row[SEAT_ROUNDS] == best,
            seat: row.clone(),
        });
    }
    out
}

/// CreateRoom / JoinRoom: the seat's device (a dedicated server with the store only). A join with the toggle off hides the device's
/// rows; on shows them again.
pub(super) fn stats_seat(store: Option<&Arc<StatsStore>>, room: &mut LobbyRoom, slot: u8, ext: &RequestExt) {
    let Some(store) = store else {
        return;
    };
    match ext.dev.as_deref().filter(|k| stats_key_valid(k)) {
        Some(key) => {
            let dev = crate::stats_store::dev_id(key);
            let on = ext.stats == Some(true);
            let label = crate::stats_store::clean(ext.dlabel.as_deref().unwrap_or(""), crate::stats_store::LABEL_MAX);
            store.note_device(&dev, on);
            room.stats.seats.insert(slot, SeatDev { dev, label, on });
        }
        None => {
            room.stats.seats.remove(&slot);
        }
    }
}

impl Lobby {
    /// The leaderboard store, on a dedicated server only.
    pub(super) fn stats_store(&self) -> Option<Arc<StatsStore>> {
        if self.cfg.mode == mode::DEDICATED {
            self.cfg.stats.clone()
        } else {
            None
        }
    }

    /// StatsReport: a seated real station's scorecard of a finished game of the running match.
    pub(super) fn stats_report(&mut self, room_id: &str, slot: u8, tok: &Option<String>, on: Option<bool>, res: StatsResult) -> ServerResponse {
        let Some(store) = self.stats_store() else {
            return err(ERR_STATS_OFF);
        };
        if !result_ok(&res) {
            return err(ERR_STATS_BAD);
        }
        let settled = std::cell::RefCell::new(Vec::new());
        let out = &settled;
        let r = self.slot_op(room_id, slot, tok, move |room, slot, _| {
            if let (Some(on), Some(d)) = (on, room.stats.seats.get_mut(&slot)) {
                if d.on != on {
                    d.on = on;
                    store.note_device(&d.dev, on);
                }
            }
            if !room.in_game || !room.stats.members.contains(&slot) {
                return None; // nothing to vote on (a late answer after the match, or a station that joined the match later)
            }
            let game = res.game;
            if room.stats.counted.contains(&game) {
                return None;
            }
            let votes = room.stats.votes.entry(game).or_default();
            if votes.iter().any(|(s, _)| *s == slot) {
                return None; // one vote per station and game: the first stands
            }
            votes.push((slot, res));
            while room.stats.votes.len() > GAMES_KEPT {
                let oldest = *room.stats.votes.keys().next().unwrap();
                room.stats.votes.remove(&oldest);
            }
            *out.borrow_mut() = settle(&store, room);
            None
        });
        let settled = settled.into_inner();
        if !settled.is_empty() {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            log_settled(&mut self.evlog, room_id, rr, settled);
        }
        r
    }

    /// Ruling 348 (b): a station left the running match (its relay session "gone", or it left the room): the games it held up are
    /// settled over the stations still in it.
    pub(super) fn stats_on_leave(&mut self, rr: u32) {
        let Some(store) = self.stats_store() else {
            return;
        };
        for (id, room) in self.rooms.iter_mut().filter(|(_, r)| r.relay_room == Some(rr)) {
            let settled = settle(&store, room);
            if !settled.is_empty() {
                log_settled(&mut self.evlog, id, Some(rr), settled);
            }
        }
    }

    /// `features` "stats" in the list and `stats: true` in the room states, and the `STATS_*` codes, only with the store.
    pub fn extend_stats(&self, x: &mut ServerResponseExt) {
        if self.stats_store().is_none() {
            return;
        }
        match x {
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    if self.rooms.contains_key(&s.s.room_id) {
                        s.features.get_or_insert_with(Vec::new).push(FEATURE_STATS.to_string());
                    }
                }
            }
            ServerResponseExt::JoinedRoom { room, .. } | ServerResponseExt::RoomState { room, .. } => {
                if self.rooms.contains_key(&room.room_id) {
                    room.stats = Some(true);
                }
            }
            ServerResponseExt::Error { message, code } if code.is_none() => {
                *code = match message.as_str() {
                    ERR_STATS_BAD => Some(STATS_BAD.into()),
                    _ => None,
                };
            }
            _ => {}
        }
    }
}

/// StatsList / StatsMine: answered before the lobby's lock (the store has its own), like the event calendar.
pub fn is_stats_request(req: &ClientRequest) -> bool {
    matches!(req, ClientRequest::StatsList { .. } | ClientRequest::StatsMine { .. })
}

fn error(message: &str, code: &str) -> ServerResponseExt {
    ServerResponseExt::Error { message: message.to_string(), code: Some(code.to_string()) }
}

pub fn refusal(e: crate::stats_store::StatsErr) -> ServerResponseExt {
    use crate::stats_store::StatsErr;
    match e {
        StatsErr::Bad => error(ERR_STATS_BAD, STATS_BAD),
        StatsErr::Limit => error(ERR_STATS_LIMIT, STATS_LIMIT),
        StatsErr::Busy => error(ERR_STATS_BUSY, STATS_BUSY),
    }
}

/// The answer of a StatsList / StatsMine (None: another request). `store` None (LAN mode, `--stats off`) = STATS_OFF.
pub fn answer(req: &ClientRequest, store: Option<&Arc<StatsStore>>, peer: IpAddr, exempt: bool) -> Option<ServerResponseExt> {
    if !is_stats_request(req) {
        return None;
    }
    let Some(s) = store else {
        return Some(error(ERR_STATS_OFF, STATS_OFF));
    };
    let src = if exempt { None } else { Some(crate::util::limit_key(peer)) };
    Some(match req {
        ClientRequest::StatsList { sort, key } => match s.list(sort, key.as_deref(), src) {
            Ok(t) => ServerResponseExt::StatsTable {
                cols: STATS_COLS.iter().map(|c| c.to_string()).collect(),
                sort: t.sort,
                total: t.total,
                rows: t.rows,
                mine: t.mine,
            },
            Err(e) => refusal(e),
        },
        ClientRequest::StatsMine { key, on, reset } => match s.mine(key, *on, *reset, src) {
            Ok((on, removed)) => ServerResponseExt::StatsDone { on, removed },
            Err(e) => refusal(e),
        },
        _ => return None,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn card(game: u32, rounds_won: &[u32], kills: &[u32]) -> StatsResult {
        let n = rounds_won.len();
        let seats = (0..n)
            .map(|s| {
                let mut v = vec![0u32; STATS_SEAT_COLS.len()];
                v[SEAT_ROUNDS] = rounds_won[s];
                v[1] = kills[s];
                v
            })
            .collect();
        StatsResult { game, n: n as u8, rounds: rounds_won.iter().sum::<u32>().max(1), seats }
    }

    fn members(v: &[u8]) -> BTreeSet<u8> {
        v.iter().copied().collect()
    }

    #[test]
    fn majority_needs_two_and_more_than_half() {
        let c = card(1, &[2, 1, 0, 0], &[3, 1, 0, 2]);
        // one station alone never counts, even in a one-station match
        assert!(majority(&[(0, c.clone())], &members(&[0])).is_none());
        assert!(majority(&[(0, c.clone())], &members(&[0, 1])).is_none());
        assert_eq!(majority(&[(0, c.clone()), (1, c.clone())], &members(&[0, 1])), Some(c.clone()));
        // 2 of 4 is not more than half
        assert!(majority(&[(0, c.clone()), (1, c.clone())], &members(&[0, 1, 2, 3])).is_none());
        let mut other = c.clone();
        other.seats[1][1] = 9;
        assert!(majority(&[(0, c.clone()), (1, c.clone()), (2, other.clone())], &members(&[0, 1, 2, 3])).is_none());
        assert_eq!(majority(&[(0, c.clone()), (1, other.clone()), (2, c.clone()), (3, c.clone())], &members(&[0, 1, 2, 3])), Some(c.clone()));
        // a vote from a slot that is not a station of the match is not counted
        assert!(majority(&[(0, c.clone()), (5, c.clone())], &members(&[0, 1])).is_none());
    }

    #[test]
    fn ruling_348_majority_over_the_stations_still_in_the_match() {
        let c = card(1, &[2, 1, 0, 0], &[3, 1, 0, 2]);
        let m4 = members(&[0, 1, 2, 3]);
        // 2 of 4 left before The Result (K1) without a card: the 2 that played on count the game
        let v = [(0, c.clone()), (2, c.clone())];
        assert_eq!(stations(&v, &m4, &members(&[0, 2])), members(&[0, 2]));
        assert_eq!(verdict(1, &v, &m4, &members(&[0, 2])), Verdict::Count(c.clone()));
        // ... but not while the two others are still in it (they may still send theirs)
        assert_eq!(verdict(1, &v, &m4, &m4), Verdict::Wait);
        // a station that sent its card and left afterwards keeps its vote and its place
        let v3 = [(0, c.clone()), (1, c.clone())];
        assert_eq!(stations(&v3, &m4, &members(&[0, 2])), members(&[0, 1, 2]));
        assert_eq!(verdict(1, &v3, &m4, &members(&[0, 2])), Verdict::Count(c.clone()));
        // (a) one human station left: never counted, no event
        assert_eq!(verdict(1, &[(0, c.clone())], &m4, &members(&[0])), Verdict::Single);
        assert_eq!(verdict(1, &[(0, c.clone())], &members(&[0]), &members(&[0])), Verdict::Single);
        // a slot that is not a station of the match never counts and never makes a station
        assert_eq!(verdict(1, &[(0, c.clone()), (6, c.clone())], &m4, &members(&[0, 6])), Verdict::Single);
        // (c) disagreement: settled at once when no majority can come any more
        let mut o = c.clone();
        o.seats[1][1] = 9;
        let d = verdict(4, &[(0, c.clone()), (2, o.clone())], &m4, &members(&[0, 2]));
        assert_eq!(d, Verdict::Disagree(Disagree { game: 4, stations: 2, votes: 2, groups: vec![vec![0], vec![2]] }));
        if let Verdict::Disagree(d) = d {
            assert_eq!(d.groups_text(), "0/2");
        }
        // 2 against 1 with a fourth still in the match: 3 of 4 is still possible
        assert_eq!(verdict(1, &[(0, c.clone()), (1, c.clone()), (2, o.clone())], &m4, &m4), Verdict::Wait);
        // 2 against 2: settled, the bigger group first, ties by the lower slot
        let d = verdict(1, &[(3, c.clone()), (1, o.clone()), (2, c.clone()), (0, o.clone())], &m4, &m4);
        assert_eq!(d, Verdict::Disagree(Disagree { game: 1, stations: 4, votes: 4, groups: vec![vec![0, 1], vec![2, 3]] }));
        // 1 / 1 / 1 with a fourth still to come: no majority possible
        let mut p = c.clone();
        p.seats[2][1] = 5;
        let d = verdict(2, &[(0, c.clone()), (1, o.clone()), (2, p.clone())], &m4, &m4);
        assert!(matches!(d, Verdict::Disagree(Disagree { stations: 4, votes: 3, .. })), "{:?}", d);
        // the Kâhin points alone never make a disagreement
        let mut k = c.clone();
        k.seats[0][SEAT_KAHIN] = 40;
        assert!(matches!(verdict(1, &[(0, c.clone()), (1, k)], &members(&[0, 1]), &members(&[0, 1])), Verdict::Count(_)));
    }

    #[test]
    fn kahin_points_by_most_common_value() {
        let mut a = card(1, &[1, 0], &[1, 0]);
        a.seats[1][SEAT_KAHIN] = 30;
        let mut b = a.clone();
        b.seats[1][SEAT_KAHIN] = 20;
        let m = majority(&[(0, a.clone()), (1, b.clone()), (2, a.clone())], &members(&[0, 1, 2])).unwrap();
        assert_eq!(m.seats[1][SEAT_KAHIN], 30);
        let m = majority(&[(0, a.clone()), (1, b.clone())], &members(&[0, 1])).unwrap();
        assert_eq!(m.seats[1][SEAT_KAHIN], 20, "a tie takes the smaller");
    }

    #[test]
    fn result_bounds() {
        assert!(result_ok(&card(1, &[1, 0], &[0, 0])));
        assert!(!result_ok(&card(0, &[1, 0], &[0, 0])), "game 0");
        assert!(!result_ok(&card(1, &[1], &[0])), "one seat");
        let mut c = card(1, &[1, 0], &[0, 0]);
        c.seats[0].push(1);
        assert!(!result_ok(&c), "a row too long");
        let mut c = card(1, &[1, 0], &[0, 0]);
        c.seats[1][3] = SEAT_VALUE_MAX + 1;
        assert!(!result_ok(&c));
        let mut c = card(1, &[1, 0], &[0, 0]);
        c.seats[0][SEAT_ROUNDS] = 5;
        assert!(!result_ok(&c), "more rounds won than played");
        let mut c = card(1, &[1, 0], &[0, 0]);
        c.n = 3;
        assert!(!result_ok(&c), "n and the rows disagree");
    }

    fn dev(i: u8) -> SeatDev {
        SeatDev { dev: format!("{:032x}", i), label: "macOS".into(), on: true }
    }

    #[test]
    fn entries_skip_computer_seats_off_devices_and_late_seats_and_file_guests_under_the_owner() {
        let mut rs = RoomStats::default();
        // slot 0 (owner), slot 1 = its Party guest, slot 2 another device with the toggle off, slot 3 a device without a key
        rs.members = members(&[0, 2, 3]);
        rs.names.insert(0, ("Ayla".into(), None));
        rs.names.insert(1, ("Misafir".into(), Some(0)));
        rs.names.insert(2, ("Berk".into(), None));
        rs.names.insert(3, ("Cem".into(), None));
        rs.seats.insert(0, dev(1));
        rs.seats.insert(2, SeatDev { on: false, ..dev(2) });
        // DS aids: slot 0 -> 0, guest -> 1, slot 2 -> 2, slot 3 -> 3, slot 6 (a later taker) -> 4; seat 5 is a computer
        let aids: HashMap<u8, u8> = [(0, 0), (1, 1), (2, 2), (3, 3), (6, 4)].into_iter().collect();
        let c = card(1, &[0, 2, 1, 0, 0, 2], &[1, 2, 3, 4, 5, 6]);
        let e = entries(&c, &rs, &aids);
        assert_eq!(e.len(), 2);
        assert_eq!((e[0].name.as_str(), e[0].guest, e[0].win), ("Ayla", false, false));
        assert_eq!((e[1].name.as_str(), e[1].guest, e[1].win, e[1].dev.as_str()), ("Misafir", true, true, dev(1).dev.as_str()));
        // a game of draws has no winner
        let c = card(2, &[0, 0, 0, 0, 0, 0], &[0; 6]);
        assert!(entries(&c, &rs, &aids).iter().all(|e| !e.win));
    }
}
