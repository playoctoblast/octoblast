//! 3.5 SEC-8 (docs/v35/SEC-8.md; SEC1-08, PLAN §8.1 ruling 166): private rooms and the host kick. A child module of
//! `lobby`, like `lobby_spect`; the C++ twin is `app20/lansrv/src/lobby_private.cpp` (same refusals, same JSON).
//!
//! * `CreateRoom` with `private: true` makes a private room with a join code: [`CODE_LEN`] symbols of
//!   [`crate::proto::lobby::ROOM_CODE_ALPHABET`] from the OS random source. The code travels only inside the encrypted lobby
//!   (B2L/3): in the creator's JoinedRoom and in the answers to the room's current host (`RoomDetailExt.join_code`). It is
//!   never logged: the event log and every refusal reason name no code.
//! * `JoinRoom` and `SpectateRoom` (also mode "take") of a private room need `code`. The comparison is constant time over
//!   the normalised code (upper case, letters and digits only, so "abc-def" works). A wrong or missing code answers
//!   `ROOM_CODE`. Wrong codes are rate-limited per source address (the /64 of an IPv6 source): a source with
//!   [`CODE_BURST`] failures and no refill is refused WITHOUT looking at its code (`ROOM_CODE_RATE`), so throttling
//!   leaks nothing; a right code costs nothing. This limit is not part of `--abuse`: it holds with `--abuse off` too.
//! * The room list shows a private room as [`PRIVATE_ROOM_NAME`] with an empty host name and `private: true`; the member
//!   count and `in_game` stay (they are not names).
//! * `KickPlayer` (the host only): the seat is removed exactly as a `LeaveRoom` removes it (token revoked, chat line,
//!   `departed` entry with why "kicked", the host's own answer is the new RoomState). The removed token is remembered
//!   (eight per room), so the kicked app's next request answers `KICKED` instead of "unauthorised".
//!   3.5 ODA-AT (ruling 254): the room counts the kicks of each source address (the same key as the join limits:
//!   [`crate::util::limit_key`], the IPv4 address or the IPv6 /64; loopback sources never count: test harnesses share one
//!   address). After the first and the second kick the address may join the room again at once (a normal join, also from
//!   the list); the [`KICK_BAN_AT`]-th kick is a room ban: the kicked app hears `KICK_BANNED` and every later join of that
//!   address to THIS room answers `KICK_BANNED`. The counts live in the room: a new room (even one of the same name and
//!   creator) starts clean, a host migration keeps the room and its counts. (Before ODA-AT the first kick blocked the address
//!   for five minutes, which acted as a ban: CO-5.)
//!   In a running match the kick takes the K1 leave path: the seat leaves the lobby at once; its relay session is not touched.
//!   The kicked app answers `KICKED` by leaving the match through its own "leave" path (a BYE: VI-1 "left"), after which the
//!   seat stands still for the others exactly as after a deliberate leave (K1, ruling in PLAN §8.1). The server adds no
//!   relay command and no lockstep path.
//!   SEC-8B (ruling 191, changed by 3.5 KATIL-35): the kick that bans (the [`KICK_BAN_AT`]-th) also drops the seat's REJOIN-1
//!   return key (`rejoin_forget`), so a RejoinRoom with it answers REJOIN_ENDED; kicks 1 and 2 keep it, like a seat that only
//!   dropped (the kicked app is offered the way back to the running match).

use std::collections::HashMap;
use std::net::IpAddr;


use super::*;

/// The code's length (symbols).
pub const CODE_LEN: usize = ROOM_CODE_LEN;
/// Wrong codes one source address may try before it is throttled, and the refill (one per 15 s).
pub const CODE_BURST: f64 = 5.0;
pub const CODE_PER_S: f64 = 1.0 / 15.0;
/// 3.5 ODA-AT (ruling 254): the kick of one source address that bans it from the room (the first ones do not).
pub const KICK_BAN_AT: u8 = 3;
/// Tokens remembered per room.
pub const KICK_KEEP: usize = 8;
/// Source addresses whose kicks a room counts (bounded memory: the oldest address that is not banned goes first).
pub const KICK_COUNT_KEEP: usize = 32;
/// Tracked sources of the wrong-code table (bounded memory).
const GUARD_MAX: usize = 4096;

pub const ERR_ROOM_CODE: &str = "Oda kodu gerekli ya da yanlis.";
pub const ERR_CODE_RATE: &str = "Cok fazla yanlis kod; biraz bekleyip tekrar dene.";
pub const ERR_KICKED: &str = "Oda sahibi seni odadan cikardi.";
/// 3.5 ODA-AT: the third kick of an address, and every later join of it to that room.
pub const ERR_KICK_BANNED: &str = "Bu odadan cikarildin ve geri donemezsin.";
pub const ERR_KICK_NOT_HOST: &str = "Sadece oda sahibi oyuncu cikarabilir!";
pub const ERR_KICK_BAD: &str = "Bu oyuncu cikarilamaz.";

/// A fresh join code from the OS random source.
pub fn new_code() -> String {
    let mut b = [0u8; CODE_LEN];
    os_random(&mut b);
    b.iter().map(|x| ROOM_CODE_ALPHABET[(*x & 31) as usize] as char).collect()
}

/// A typed code as the lobby compares it: ASCII letters and digits only, upper case, at most 16 of them.
pub fn norm_code(s: &str) -> String {
    s.chars().filter(|c| c.is_ascii_alphanumeric()).map(|c| c.to_ascii_uppercase()).take(16).collect()
}

/// Constant-time equality of two normalised codes (the length leaks; the content does not).
pub fn code_eq(a: &str, b: &str) -> bool {
    let (a, b) = (a.as_bytes(), b.as_bytes());
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

/// Failed codes per source: a token bucket charged only by a failure, checked before the code is compared.
#[derive(Default)]
pub struct CodeGuard {
    t: HashMap<IpAddr, (f64, u64)>,
}

impl CodeGuard {
    fn refill(b: &mut (f64, u64), now: u64) {
        if b.1 == 0 {
            b.0 = CODE_BURST;
        } else {
            b.0 = (b.0 + now.saturating_sub(b.1) as f64 / 1e6 * CODE_PER_S).min(CODE_BURST);
        }
        b.1 = now.max(1);
    }

    /// True while `key` may still try a code (it has at least one failure left).
    pub fn may_try(&mut self, key: IpAddr, now: u64) -> bool {
        match self.t.get_mut(&key) {
            Some(b) => {
                Self::refill(b, now);
                b.0 >= 1.0
            }
            None => true,
        }
    }

    /// One failed code from `key`.
    pub fn fail(&mut self, key: IpAddr, now: u64) {
        if self.t.len() >= GUARD_MAX && !self.t.contains_key(&key) {
            // bounded: forget the sources that have refilled completely, then (if still full) the whole table
            self.t.retain(|_, b| {
                Self::refill(b, now);
                b.0 < CODE_BURST
            });
            if self.t.len() >= GUARD_MAX {
                self.t.clear();
            }
        }
        let b = self.t.entry(key).or_insert((0.0, 0));
        Self::refill(b, now);
        b.0 = (b.0 - 1.0).max(0.0);
    }

    pub fn tracked(&self) -> usize {
        self.t.len()
    }
}

impl LobbyRoom {
    /// A private room's name and host name are hidden in the list (SEC1-08).
    pub(super) fn is_private(&self) -> bool {
        self.code.is_some()
    }
}

impl Lobby {
    /// CreateRoom: `private` gives the room a code.
    pub(super) fn private_create(&self, room: &mut LobbyRoom, ext: &RequestExt) {
        if ext.private {
            room.code = Some(new_code());
        }
    }

    /// `Ok` when `room_id` is public, or when `given` is its code; else the refusal (`ROOM_CODE` / `ROOM_CODE_RATE`).
    /// A room that does not exist passes (the caller answers "not found"). Never logs the code.
    pub(super) fn check_code(&mut self, room_id: &str, given: &Option<String>, peer_ip: IpAddr) -> Result<(), ServerResponse> {
        let Some(code) = self.rooms.get(room_id).and_then(|r| r.code.clone()) else {
            return Ok(());
        };
        let exempt = self.cfg.rate_exempt(peer_ip);
        let key = crate::util::limit_key(peer_ip);
        let now = self.clock.now_us();
        if !exempt && !self.code_guard.may_try(key, now) {
            self.abuse.join_limited += 1;
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            self.evlog.reject(Some(room_id), rr, "room_code_rate");
            return Err(err(ERR_CODE_RATE));
        }
        let ok = given.as_ref().map_or(false, |g| code_eq(&norm_code(g), &code));
        if ok {
            return Ok(());
        }
        if !exempt {
            self.code_guard.fail(key, now);
        }
        let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
        self.evlog.reject(Some(room_id), rr, "room_code");
        Err(err(ERR_ROOM_CODE))
    }

    /// 3.5 ODA-AT: a source address the room banned (its [`KICK_BAN_AT`]-th kick) is refused; one kicked fewer times joins.
    pub(super) fn check_kick_ban(&mut self, room_id: &str, peer_ip: IpAddr) -> Result<(), ServerResponse> {
        let key = crate::util::limit_key(peer_ip);
        let Some(room) = self.rooms.get(room_id) else { return Ok(()) };
        if room.kick_count.iter().any(|(k, n)| *k == key && *n >= KICK_BAN_AT) {
            let rr = room.relay_room;
            self.evlog.reject(Some(room_id), rr, "kick_banned");
            return Err(err(ERR_KICK_BANNED));
        }
        Ok(())
    }

    /// KickPlayer (module doc).
    pub(super) fn kick_player(&mut self, room_id: &str, slot: u8, tok: &Option<String>, target: u8, peer_ip: IpAddr) -> ServerResponse {
        let done = std::cell::Cell::new(false);
        let kicks = std::cell::Cell::new(0u8);
        let rj = std::cell::Cell::new(None::<(u8, Option<u32>)>);   // 3.6 KATIL-1: a returning station's registration that went
        let (d, k, r) = (&done, &kicks, &rj);
        let resp = self.slot_op(room_id, slot, tok, move |room, slot, _| {
            if !room.players.iter().any(|p| p.slot == slot && p.is_host) {
                return Some(err(ERR_KICK_NOT_HOST));
            }
            if target == slot || room.party.is_virtual(target) {
                return Some(err(ERR_KICK_BAD));
            }
            // 3.6 KATIL-1: a seat the host kicked earlier in this match that came back ("Oyuna dön") has no lobby seat, but its returning
            // station plays it: the kick ends that registration (the returning station is listed in the room's players, see `detail`)
            let seat = room.players.iter().position(|p| p.slot == target);
            let ret = room.rejoiner_of(target);
            if seat.is_none() && ret.is_none() {
                return Some(err(ERR_KICK_BAD));
            }
            let name = match seat {
                Some(pos) => room.players.remove(pos).name,
                None => ret.as_ref().map(|r| r.0.clone()).unwrap_or_default(),
            };
            room.lcap_forget(target);
            room.bets_forget(target);
            room.last_seen.remove(&target);
            // 3.5 ODA-AT (ruling 254): count the kick of this address in this room; the KICK_BAN_AT-th bans it
            let mut banned = false;
            let addr = room.peers.remove(&target).or_else(|| ret.as_ref().and_then(|r| r.1));
            if let Some(a) = addr {
                if !a.is_loopback() {
                    let key = crate::util::limit_key(a);
                    let n = match room.kick_count.iter_mut().find(|(k, _)| *k == key) {
                        Some(e) => {
                            e.1 = e.1.saturating_add(1);
                            e.1
                        }
                        None => {
                            room.kick_count.push((key, 1));
                            1
                        }
                    };
                    banned = n >= KICK_BAN_AT;
                    while room.kick_count.len() > KICK_COUNT_KEEP {
                        let i = room.kick_count.iter().position(|(_, n)| *n < KICK_BAN_AT).unwrap_or(0);
                        room.kick_count.remove(i);
                    }
                    k.set(n);
                }
            }
            if let Some(t) = room.tokens.remove(&target) {
                room.kicked.push((t, banned));
                while room.kicked.len() > KICK_KEEP {
                    room.kicked.remove(0);
                }
            }
            if ret.is_some() {
                r.set(room.kick_rejoiner(target, banned));
            }
            if room.in_game {
                room.kicked_names.insert(target, name.clone());   // 3.6 KATIL-1: a return keeps the name
            }
            // 3.5 KATIL-35 (owner, 2 Dec 2026): kicks 1 and 2 keep the seat's return key (the kicked player is offered the way back like
            // anyone out of a running game; SEC-8B's ruling 191 is relaxed for them); the ban kick drops it: no return, no offer
            if banned {
                room.rejoin_forget(target);
            }
            room.caps.remove(&target);
            room.push_chat(format!("[Sistem] {} oda sahibi tarafindan cikarildi.", name));
            room.note_departed(&name, "kicked");
            lobby_party::owner_left(room, target);
            d.set(true);
            None
        });
        let _ = peer_ip;
        if let (Some((idx, Some(rr))), Some(tx)) = (rj.get(), self.relay.as_ref()) {
            let _ = tx.send(RelayCmd::RemoveSpectator { room: rr, spect: idx });   // 3.6 KATIL-1: the relay ends its session: the seat stands still
        }
        if done.get() {
            let rr = self.rooms.get(room_id).and_then(|r| r.relay_room);
            let mut f: Vec<(&str, serde_json::Value)> = vec![("slot", target.into()), ("why", "kicked".into())];
            if kicks.get() > 0 {
                f.push(("kicks", kicks.get().into())); // ODA-AT: this address's kicks in this room (no name, no address)
            }
            self.evlog.push(Some(room_id), rr, "leave", f);
        }
        resp
    }

    /// True when `tok` is the token of a seat the host removed from `room_id`.
    pub(super) fn token_was_kicked(&self, room_id: &str, tok: &Option<String>) -> bool {
        self.kicked_answer(room_id, tok).is_some()
    }

    /// 3.5 ODA-AT: what a removed seat's token is told: `KICKED` (it may join again) or, after the ban kick, `KICK_BANNED`.
    pub(super) fn kicked_answer(&self, room_id: &str, tok: &Option<String>) -> Option<&'static str> {
        match (self.rooms.get(room_id), tok) {
            (Some(r), Some(t)) => r.kicked.iter().fold(None, |acc, (k, banned)| {
                if ct_eq(t, k) {
                    Some(if *banned { ERR_KICK_BANNED } else { ERR_KICKED })
                } else {
                    acc
                }
            }),
            _ => None,
        }
    }

    /// SEC-8: the `ROOM_CODE` / `ROOM_CODE_RATE` / `KICKED` codes, `private` in the list, `join_code` for the host.
    pub fn extend_private(&self, x: &mut ServerResponseExt, seat: &Option<(String, u8, String)>) {
        match x {
            ServerResponseExt::Error { message, code } => {
                let c = match message.as_str() {
                    ERR_ROOM_CODE => ROOM_CODE,
                    ERR_CODE_RATE => ROOM_CODE_RATE,
                    ERR_KICKED => KICKED,
                    ERR_KICK_BANNED => KICK_BANNED, // ODA-AT
                    lobby_speed::ERR_SPEED_GATE => SPEED_GATE,   // HIZ-KAPI
                    _ => return,
                };
                *code = Some(c.to_string());
            }
            ServerResponseExt::RoomList { rooms, .. } => {
                for s in rooms.iter_mut() {
                    if self.rooms.get(&s.s.room_id).map_or(false, |r| r.is_private()) {
                        s.private = Some(true);
                    }
                }
            }
            ServerResponseExt::JoinedRoom { assigned_slot, room, player_token: Some(t) } => {
                let (s, t) = (*assigned_slot, t.clone());
                self.fill_join_code(room, s, &t);
            }
            ServerResponseExt::RoomState { room, .. } => {
                if let Some((id, s, t)) = seat {
                    if *id == room.room_id {
                        self.fill_join_code(room, *s, t);
                    }
                }
            }
            _ => {}
        }
    }

    fn fill_join_code(&self, room: &mut RoomDetailExt, slot: u8, tok: &str) {
        let Some(lr) = self.rooms.get(&room.room_id) else { return };
        let Some(code) = lr.code.as_ref() else { return };
        let is_host = lr.players.iter().any(|p| p.slot == slot && p.is_host);
        if is_host && lr.tokens.get(&slot).map_or(false, |t| ct_eq(t, tok)) && !lr.party.is_virtual(slot) {
            room.join_code = Some(code.clone());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::proto::wire::mode;
    use std::net::Ipv4Addr;

    fn ip(n: u8) -> IpAddr {
        IpAddr::V4(Ipv4Addr::new(203, 0, 113, n))
    }

    fn lobby(mode_: u8) -> Lobby {
        let mut cfg = LobbyConfig::new(mode_, "192.0.2.1".into());
        cfg.rate_exempt_loopback = false;
        cfg.create_burst = 0.0;
        cfg.join_burst = 0.0;
        Lobby::new(cfg, None)
    }

    /// A request line with the extension fields of `ext` as a client writes it.
    fn call(l: &mut Lobby, req: &ClientRequest, ext: RequestExt, from: IpAddr) -> ServerResponseExt {
        let text = request_line(req, &ext);
        let parsed: ClientRequest = serde_json::from_str(&text).unwrap();
        let ext2 = request_ext(&text);
        let seat = voice_seat(&parsed);
        let r = l.handle_ext(parsed, ext2, from);
        let mut x = l.extend(r);
        l.extend_voice(&mut x, seat.clone());
        l.extend_private(&mut x, &seat);
        x
    }

    fn create_req(name: &str) -> ClientRequest {
        ClientRequest::CreateRoom { room_name: name.into(), player_name: "Host".into(), client_ip_override: None, client_build: None, net_proto: None }
    }

    fn join_req(room: &str, name: &str) -> ClientRequest {
        ClientRequest::JoinRoom { room_id: room.into(), player_name: name.into(), client_ip_override: None, client_build: None, net_proto: None }
    }

    fn private_room(l: &mut Lobby, from: IpAddr) -> (String, String, String) {
        let x = call(l, &create_req("Gizli Oda"), RequestExt { private: true, ..Default::default() }, from);
        match x {
            ServerResponseExt::JoinedRoom { room, player_token: Some(t), .. } => (room.room_id, t, room.join_code.expect("the creator gets the code")),
            o => panic!("{o:?}"),
        }
    }

    fn err_code(x: &ServerResponseExt) -> Option<&str> {
        match x {
            ServerResponseExt::Error { code, .. } => code.as_deref(),
            _ => None,
        }
    }

    #[test]
    fn codes_use_the_alphabet_and_compare_normalised() {
        for _ in 0..200 {
            let c = new_code();
            assert_eq!(c.len(), CODE_LEN);
            assert!(c.bytes().all(|b| ROOM_CODE_ALPHABET.contains(&b)), "{c}");
        }
        assert_ne!(new_code(), new_code());
        assert_eq!(norm_code(" ab-c d\u{e9}2\n"), "ABCD2");
        assert!(code_eq("ABC234", &norm_code("abc-234")));
        assert!(!code_eq("ABC234", "ABC235"));
        assert!(!code_eq("ABC234", "ABC23"));
    }

    #[test]
    fn a_private_room_needs_its_code_and_the_list_hides_its_name() {
        let mut l = lobby(mode::DEDICATED);
        let (rid, _tok, code) = private_room(&mut l, ip(1));
        assert_eq!(code.len(), CODE_LEN);
        // the list: name hidden, host name hidden, private marked, counts kept
        match call(&mut l, &ClientRequest::ListRooms, RequestExt::default(), ip(2)) {
            ServerResponseExt::RoomList { rooms, .. } => {
                assert_eq!(rooms.len(), 1);
                assert_eq!(rooms[0].s.room_name, PRIVATE_ROOM_NAME);
                assert_eq!(rooms[0].s.host_name, "");
                assert_eq!(rooms[0].private, Some(true));
                assert_eq!(rooms[0].s.player_count, 1);
                let j = serde_json::to_string(&rooms[0]).unwrap();
                assert!(!j.contains("Gizli") && !j.contains("Host"), "{j}");
            }
            o => panic!("{o:?}"),
        }
        // no code, a wrong code: ROOM_CODE; the right one (typed loosely) joins
        let x = call(&mut l, &join_req(&rid, "Misafir"), RequestExt::default(), ip(2));
        assert_eq!(err_code(&x), Some(ROOM_CODE));
        let x = call(&mut l, &join_req(&rid, "Misafir"), RequestExt { code: Some("ZZZZZZ".into()), ..Default::default() }, ip(2));
        assert_eq!(err_code(&x), Some(ROOM_CODE));
        let loose = format!("{}-{}", code[..3].to_lowercase(), &code[3..]);
        let x = call(&mut l, &join_req(&rid, "Misafir"), RequestExt { code: Some(loose), ..Default::default() }, ip(2));
        match x {
            ServerResponseExt::JoinedRoom { assigned_slot, room, .. } => {
                assert_eq!(assigned_slot, 1);
                assert_eq!(room.join_code, None, "a guest never gets the code back");
            }
            o => panic!("{o:?}"),
        }
        // a public room is byte-identical to a server before SEC-8
        let x = call(&mut l, &create_req("Acik"), RequestExt::default(), ip(3));
        let j = serde_json::to_string(&x).unwrap();
        assert!(!j.contains("join_code") && !j.contains("private"), "{j}");
        match call(&mut l, &ClientRequest::ListRooms, RequestExt::default(), ip(2)) {
            ServerResponseExt::RoomList { rooms, .. } => {
                let pub_ = rooms.iter().find(|r| r.s.room_name == "Acik").unwrap();
                assert_eq!(pub_.private, None);
                assert!(!serde_json::to_string(pub_).unwrap().contains("private"));
            }
            o => panic!("{o:?}"),
        }
    }

    #[test]
    fn wrong_codes_are_throttled_per_address_and_the_throttle_does_not_look_at_the_code() {
        let mut l = lobby(mode::DEDICATED);
        let (rid, _t, code) = private_room(&mut l, ip(1));
        // five wrong codes from one address, then even the right one is refused (without being compared)
        for i in 0..5 {
            let x = call(&mut l, &join_req(&rid, "A"), RequestExt { code: Some(format!("BAD{i}22")), ..Default::default() }, ip(9));
            assert_eq!(err_code(&x), Some(ROOM_CODE), "attempt {i}");
        }
        let x = call(&mut l, &join_req(&rid, "A"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(9));
        assert_eq!(err_code(&x), Some(ROOM_CODE_RATE), "the right code is refused while throttled");
        let x = call(&mut l, &join_req(&rid, "A"), RequestExt { code: Some("QQQQQQ".into()), ..Default::default() }, ip(9));
        assert_eq!(err_code(&x), Some(ROOM_CODE_RATE));
        // another address is not affected
        let x = call(&mut l, &join_req(&rid, "B"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(10));
        assert!(matches!(x, ServerResponseExt::JoinedRoom { .. }));
        // a right code costs nothing: a seated friend can try many rooms' right codes
        assert!(l.code_guard.tracked() >= 1);
        // a slash-64 IPv6 source shares one bucket
        let a: IpAddr = "2001:db8:1:2::1".parse().unwrap();
        let b: IpAddr = "2001:db8:1:2:ffff::7".parse().unwrap();
        for _ in 0..5 {
            let _ = call(&mut l, &join_req(&rid, "C"), RequestExt { code: Some("NOPE22".into()), ..Default::default() }, a);
        }
        let x = call(&mut l, &join_req(&rid, "C"), RequestExt { code: Some("NOPE22".into()), ..Default::default() }, b);
        assert_eq!(err_code(&x), Some(ROOM_CODE_RATE));
    }

    #[test]
    fn the_guard_refills_and_stays_bounded() {
        let mut g = CodeGuard::default();
        let k = ip(1);
        for _ in 0..5 {
            assert!(g.may_try(k, 1_000_000));
            g.fail(k, 1_000_000);
        }
        assert!(!g.may_try(k, 1_000_000));
        assert!(!g.may_try(k, 1_000_000 + 14_000_000));
        assert!(g.may_try(k, 1_000_000 + 16_000_000), "one try per 15 s comes back");
        for i in 0..(GUARD_MAX as u32 + 50) {
            let a = IpAddr::V4(Ipv4Addr::from(0x0a00_0000 + i));
            g.fail(a, 2_000_000);
        }
        assert!(g.tracked() <= GUARD_MAX);
    }

    #[test]
    fn spectating_a_private_room_needs_the_code_too() {
        let mut cfg = LobbyConfig::new(mode::DEDICATED, "192.0.2.1".into());
        cfg.rate_exempt_loopback = false;
        cfg.create_burst = 0.0;
        cfg.join_burst = 0.0;
        cfg.spectate = true;
        let mut l = Lobby::new(cfg, None);
        let w = "ab".repeat(32);
        let make = |l: &mut Lobby, private: bool| {
            let x = call(l, &create_req("R"), RequestExt { private, watch: Some(w.clone()), ..Default::default() }, ip(1));
            match x {
                ServerResponseExt::JoinedRoom { room, .. } => (room.room_id, room.join_code),
                o => panic!("{o:?}"),
            }
        };
        let (rid, code) = make(&mut l, true);
        let spect = |code: Option<&str>| ClientRequest::SpectateRoom {
            room_id: rid.clone(),
            player_name: "Izle".into(),
            client_build: None,
            net_proto: None,
            watch: w.clone(),
            mode: "next".into(),
        }
        .pipe_ext(code);
        let (req, ext) = spect(None);
        assert_eq!(err_code(&call(&mut l, &req, ext, ip(5))), Some(ROOM_CODE));
        let (req, ext) = spect(Some("WRONG2"));
        assert_eq!(err_code(&call(&mut l, &req, ext, ip(5))), Some(ROOM_CODE));
        let (req, ext) = spect(code.as_deref());
        assert!(matches!(call(&mut l, &req, ext, ip(5)), ServerResponseExt::Spectating { .. }));
        // a public room needs no code
        let (rid2, none) = make(&mut l, false);
        assert!(none.is_none());
        let req = ClientRequest::SpectateRoom { room_id: rid2, player_name: "Izle".into(), client_build: None, net_proto: None, watch: w.clone(), mode: "next".into() };
        assert!(matches!(call(&mut l, &req, RequestExt::default(), ip(5)), ServerResponseExt::Spectating { .. }));
    }

    trait PipeExt {
        fn pipe_ext(self, code: Option<&str>) -> (ClientRequest, RequestExt);
    }
    impl PipeExt for ClientRequest {
        fn pipe_ext(self, code: Option<&str>) -> (ClientRequest, RequestExt) {
            (self, RequestExt { code: code.map(|c| c.to_string()), ..Default::default() })
        }
    }

    fn kick(rid: &str, slot: u8, tok: &str, target: u8) -> ClientRequest {
        ClientRequest::KickPlayer { room_id: rid.into(), slot, player_token: Some(tok.into()), target }
    }

    fn poll(rid: &str, slot: u8, tok: &str) -> ClientRequest {
        ClientRequest::PollRoom { room_id: rid.into(), slot, player_token: Some(tok.into()) }
    }

    #[test]
    fn the_host_kicks_a_seat_and_the_kicked_app_hears_kicked() {
        let mut l = lobby(mode::LAN);
        let (rid, host_tok, code) = private_room(&mut l, ip(1));
        let mut guests = Vec::new();
        for i in 0..2u8 {
            let x = call(&mut l, &join_req(&rid, &format!("G{i}")), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(20 + i));
            match x {
                ServerResponseExt::JoinedRoom { assigned_slot, player_token: Some(t), .. } => guests.push((assigned_slot, t)),
                o => panic!("{o:?}"),
            }
        }
        // a guest cannot kick; the host cannot kick itself or an empty seat
        let x = call(&mut l, &kick(&rid, guests[0].0, &guests[0].1, guests[1].0), RequestExt::default(), ip(20));
        assert!(matches!(x, ServerResponseExt::Error { ref message, .. } if message == ERR_KICK_NOT_HOST), "{x:?}");
        for bad in [0u8, 6] {
            let x = call(&mut l, &kick(&rid, 0, &host_tok, bad), RequestExt::default(), ip(1));
            assert!(matches!(x, ServerResponseExt::Error { ref message, .. } if message == ERR_KICK_BAD), "target {bad}: {x:?}");
        }
        // the host kicks guest 0: its answer is the new state, with the code (it is the host)
        let x = call(&mut l, &kick(&rid, 0, &host_tok, guests[0].0), RequestExt::default(), ip(1));
        match &x {
            ServerResponseExt::RoomState { room, .. } => {
                assert_eq!(room.players.len(), 2);
                assert!(room.players.iter().all(|p| p.p.slot != guests[0].0));
                assert_eq!(room.join_code.as_deref(), Some(code.as_str()));
                assert!(room.chat.last().unwrap().contains("cikarildi"));
                let d = room.departed.as_ref().unwrap();
                assert_eq!(d.last().unwrap().why, "kicked");
            }
            o => panic!("{o:?}"),
        }
        // the kicked app: every request says KICKED, a leave is just answered
        for req in [poll(&rid, guests[0].0, &guests[0].1), kick(&rid, guests[0].0, &guests[0].1, 1)] {
            let x = call(&mut l, &req, RequestExt::default(), ip(20));
            assert_eq!(err_code(&x), Some(KICKED), "{x:?}");
        }
        let x = call(&mut l, &ClientRequest::LeaveRoom { room_id: rid.clone(), slot: guests[0].0, player_token: Some(guests[0].1.clone()) }, RequestExt::default(), ip(20));
        assert!(matches!(x, ServerResponseExt::LeftRoom));
        // the other guest is unaffected, and a stranger's wrong token is plain unauthorised (no code)
        assert!(matches!(call(&mut l, &poll(&rid, guests[1].0, &guests[1].1), RequestExt::default(), ip(21)), ServerResponseExt::RoomState { .. }));
        let x = call(&mut l, &poll(&rid, guests[0].0, "00000000000000000000000000000000"), RequestExt::default(), ip(20));
        assert_eq!(err_code(&x), None);
        // ODA-AT (ruling 254): after the first kick the address may join again at once (with the code); another address can too
        let x = call(&mut l, &join_req(&rid, "G0"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(20));
        assert!(matches!(x, ServerResponseExt::JoinedRoom { .. }), "{x:?}");
        let x = call(&mut l, &join_req(&rid, "G9"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(30));
        assert!(matches!(x, ServerResponseExt::JoinedRoom { .. }));
    }

    fn join_tok(x: ServerResponseExt) -> (u8, String) {
        match x {
            ServerResponseExt::JoinedRoom { assigned_slot, player_token: Some(t), .. } => (assigned_slot, t),
            o => panic!("{o:?}"),
        }
    }

    /// ODA-AT (ruling 254): kicks 1 and 2 let the player back in (also into a running room's list), the 3rd kick is a ban of
    /// that room: the kicked app hears KICK_BANNED, a join (and a computer-seat take) of its address answers KICK_BANNED, other
    /// addresses and other rooms are not affected, and a new room of the same creator and name starts clean.
    #[test]
    fn the_third_kick_bans_the_address_from_this_room_only() {
        let mut l = lobby(mode::LAN);
        let host = ip(1);
        let rid = match call(&mut l, &create_req("Oda"), RequestExt::default(), host) {
            ServerResponseExt::JoinedRoom { room, .. } => room.room_id,
            o => panic!("{o:?}"),
        };
        let host_tok = l.rooms[&rid].tokens[&0].clone();
        let other = match call(&mut l, &create_req("Baska"), RequestExt::default(), ip(2)) {
            ServerResponseExt::JoinedRoom { room, .. } => room.room_id,
            o => panic!("{o:?}"),
        };
        for n in 1..=3u8 {
            let (gs, gt) = join_tok(call(&mut l, &join_req(&rid, "G"), RequestExt::default(), ip(20)));
            let x = call(&mut l, &kick(&rid, 0, &host_tok, gs), RequestExt::default(), host);
            assert!(matches!(x, ServerResponseExt::RoomState { .. }), "kick {n}: {x:?}");
            let want = if n < KICK_BAN_AT { KICKED } else { KICK_BANNED };
            assert_eq!(err_code(&call(&mut l, &poll(&rid, gs, &gt), RequestExt::default(), ip(20))), Some(want), "kick {n}");
            assert!(matches!(
                call(&mut l, &ClientRequest::LeaveRoom { room_id: rid.clone(), slot: gs, player_token: Some(gt.clone()) }, RequestExt::default(), ip(20)),
                ServerResponseExt::LeftRoom
            ));
        }
        // banned: the join and a computer-seat take of that address are refused with KICK_BANNED, with the message the apps show
        let x = call(&mut l, &join_req(&rid, "G"), RequestExt::default(), ip(20));
        assert_eq!(err_code(&x), Some(KICK_BANNED), "{x:?}");
        assert!(matches!(x, ServerResponseExt::Error { ref message, .. } if message == ERR_KICK_BANNED));
        let take = ClientRequest::SpectateRoom { room_id: rid.clone(), player_name: "G".into(), watch: "w".repeat(16), mode: "take".into(), client_build: None, net_proto: None };
        assert_eq!(err_code(&call(&mut l, &take, RequestExt::default(), ip(20))), Some(KICK_BANNED));
        // another address, the same address in another room: unaffected
        assert!(matches!(call(&mut l, &join_req(&rid, "H"), RequestExt::default(), ip(21)), ServerResponseExt::JoinedRoom { .. }));
        assert!(matches!(call(&mut l, &join_req(&other, "G"), RequestExt::default(), ip(20)), ServerResponseExt::JoinedRoom { .. }));
        // the creator leaves (the room stays with H) and makes a new room of the same name: it starts clean
        let _ = call(&mut l, &ClientRequest::LeaveRoom { room_id: rid.clone(), slot: 0, player_token: Some(host_tok) }, RequestExt::default(), host);
        let rid2 = match call(&mut l, &create_req("Oda"), RequestExt::default(), host) {
            ServerResponseExt::JoinedRoom { room, .. } => room.room_id,
            o => panic!("{o:?}"),
        };
        assert_ne!(rid2, rid);
        assert!(matches!(call(&mut l, &join_req(&rid2, "G"), RequestExt::default(), ip(20)), ServerResponseExt::JoinedRoom { .. }));
        // the old room still bans the address (it lives on with H as its host)
        assert_eq!(err_code(&call(&mut l, &join_req(&rid, "G"), RequestExt::default(), ip(20))), Some(KICK_BANNED));
    }

    /// ODA-AT: loopback sources never count (the test harnesses share 127.0.0.1); the count table is bounded and keeps bans.
    #[test]
    fn loopback_kicks_never_ban_and_the_table_keeps_its_bans() {
        let mut l = lobby(mode::LAN);
        let lo = IpAddr::V4(Ipv4Addr::LOCALHOST);
        let rid = match call(&mut l, &create_req("Oda"), RequestExt::default(), ip(1)) {
            ServerResponseExt::JoinedRoom { room, .. } => room.room_id,
            o => panic!("{o:?}"),
        };
        let host_tok = l.rooms[&rid].tokens[&0].clone();
        for _ in 0..5 {
            let (gs, gt) = join_tok(call(&mut l, &join_req(&rid, "L"), RequestExt::default(), lo));
            let _ = call(&mut l, &kick(&rid, 0, &host_tok, gs), RequestExt::default(), ip(1));
            assert_eq!(err_code(&call(&mut l, &poll(&rid, gs, &gt), RequestExt::default(), lo)), Some(KICKED));
        }
        assert!(matches!(call(&mut l, &join_req(&rid, "L"), RequestExt::default(), lo), ServerResponseExt::JoinedRoom { .. }));
        // ban one address, then kick many others once: the ban stays while the table is bounded
        let kick_from = |l: &mut Lobby, a: IpAddr| {
            let (gs, _) = join_tok(call(l, &join_req(&rid, "X"), RequestExt::default(), a));
            let _ = call(l, &kick(&rid, 0, &host_tok, gs), RequestExt::default(), ip(1));
        };
        for _ in 0..KICK_BAN_AT {
            kick_from(&mut l, ip(50));
        }
        for i in 0..(KICK_COUNT_KEEP as u8 + 8) {
            kick_from(&mut l, IpAddr::V4(Ipv4Addr::new(198, 51, 100, i)));
        }
        assert!(l.rooms[&rid].kick_count.len() <= KICK_COUNT_KEEP);
        assert_eq!(err_code(&call(&mut l, &join_req(&rid, "X"), RequestExt::default(), ip(50))), Some(KICK_BANNED));
    }

    #[test]
    fn a_kick_in_a_running_match_is_a_plain_lobby_leave() {
        let mut l = lobby(mode::LAN);
        let (rid, host_tok, code) = private_room(&mut l, ip(1));
        let x = call(&mut l, &join_req(&rid, "G"), RequestExt { code: Some(code), ..Default::default() }, ip(20));
        let (gs, gt) = match x {
            ServerResponseExt::JoinedRoom { assigned_slot, player_token: Some(t), .. } => (assigned_slot, t),
            o => panic!("{o:?}"),
        };
        let start = ClientRequest::StartGame { room_id: rid.clone(), slot: 0, player_token: Some(host_tok.clone()) };
        assert!(matches!(call(&mut l, &start, RequestExt::default(), ip(1)), ServerResponseExt::RoomState { .. }));
        let x = call(&mut l, &kick(&rid, 0, &host_tok, gs), RequestExt::default(), ip(1));
        match x {
            ServerResponseExt::RoomState { room, .. } => {
                assert!(room.in_game, "the match goes on for the others");
                assert_eq!(room.players.len(), 1);
            }
            o => panic!("{o:?}"),
        }
        assert_eq!(err_code(&call(&mut l, &poll(&rid, gs, &gt), RequestExt::default(), ip(20))), Some(KICKED));
    }

    #[test]
    fn the_host_after_a_host_change_gets_the_code() {
        let mut l = lobby(mode::LAN);
        let (rid, host_tok, code) = private_room(&mut l, ip(1));
        let x = call(&mut l, &join_req(&rid, "G"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(20));
        let (gs, gt) = match x {
            ServerResponseExt::JoinedRoom { assigned_slot, player_token: Some(t), .. } => (assigned_slot, t),
            o => panic!("{o:?}"),
        };
        // the guest's own poll never carries the code
        match call(&mut l, &poll(&rid, gs, &gt), RequestExt::default(), ip(20)) {
            ServerResponseExt::RoomState { room, .. } => assert_eq!(room.join_code, None),
            o => panic!("{o:?}"),
        }
        // the host leaves: the guest is host now and sees the code
        let _ = call(&mut l, &ClientRequest::LeaveRoom { room_id: rid.clone(), slot: 0, player_token: Some(host_tok) }, RequestExt::default(), ip(1));
        match call(&mut l, &poll(&rid, gs, &gt), RequestExt::default(), ip(20)) {
            ServerResponseExt::RoomState { room, .. } => assert_eq!(room.join_code.as_deref(), Some(code.as_str())),
            o => panic!("{o:?}"),
        }
    }

    #[test]
    fn request_fields_round_trip_and_old_lines_are_unchanged() {
        let c = create_req("R");
        assert_eq!(request_line(&c, &RequestExt::default()), serde_json::to_string(&c).unwrap());
        let line = request_line(&c, &RequestExt { private: true, ..Default::default() });
        assert!(line.ends_with(",\"private\":true}}"), "{line}");
        assert!(request_ext(&line).private);
        assert!(!request_ext(&request_line(&c, &RequestExt::default())).private);
        // "private":"yes" / 1 read as absent
        assert!(!request_ext(r#"{"CreateRoom":{"room_name":"a","player_name":"b","client_ip_override":null,"private":"yes"}}"#).private);
        let j = join_req("ODA-001", "x");
        let line = request_line(&j, &RequestExt { code: Some("ABC234".into()), ..Default::default() });
        assert!(line.ends_with(",\"code\":\"ABC234\"}}"), "{line}");
        assert_eq!(request_ext(&line).code.as_deref(), Some("ABC234"));
        assert_eq!(request_ext(&format!(r#"{{"JoinRoom":{{"room_id":"a","player_name":"b","client_ip_override":null,"code":"{}"}}}}"#, "x".repeat(40))).code, None);
        let s = ClientRequest::SpectateRoom { room_id: "a".into(), player_name: "b".into(), client_build: None, net_proto: None, watch: "c".into(), mode: "now".into() };
        let line = request_line(&s, &RequestExt { code: Some("ABC234".into()), ..Default::default() });
        assert_eq!(request_ext(&line).code.as_deref(), Some("ABC234"));
        // CreateRoom's code field is not a join code
        assert_eq!(request_ext(r#"{"CreateRoom":{"room_name":"a","player_name":"b","client_ip_override":null,"code":"ABC234"}}"#).code, None);
        let k = kick("ODA-001", 0, "tok", 3);
        let kl = serde_json::to_string(&k).unwrap();
        assert_eq!(kl, r#"{"KickPlayer":{"room_id":"ODA-001","slot":0,"player_token":"tok","target":3}}"#);
    }

    #[test]
    fn no_code_reaches_the_event_log() {
        let mut l = lobby(mode::DEDICATED);
        l.evlog.on = true;
        let (rid, _t, code) = private_room(&mut l, ip(1));
        let _ = call(&mut l, &join_req(&rid, "A"), RequestExt { code: Some("WRONG2".into()), ..Default::default() }, ip(2));
        let _ = call(&mut l, &join_req(&rid, "A"), RequestExt { code: Some(code.clone()), ..Default::default() }, ip(2));
        let (evs, _) = l.evlog.take();
        let all = evs.iter().map(|e| e.line("run")).collect::<Vec<_>>().join("\n");
        assert!(!all.contains(&code) && !all.contains("WRONG2"), "{all}");
        assert!(all.contains("room_code"), "{all}");
    }
}
