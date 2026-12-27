//! Byte-driven harness shared by the proptest suite and the libFuzzer
//! targets (`fuzz/`): it drives a [`Relay`] with 8 authenticated runner
//! sessions plus an off-path attacker, interpreting the input bytes as a
//! program of operations. Records decoded from the input (only those the
//! strict decoder accepts) are sent through real, correctly tagged
//! sessions, so the relay's state machine is exercised far beyond
//! signature checks: decode -> apply.
//!
//! SEC-5 (3.5, SEC-1 lead 3): the harnesses also run with the LIVE unit's
//! flags ([`live_relay_config`], [`live_lobby_config`], [`live_hub_config`]:
//! party, K1, hostmig, late fill, slow mark, `--l-max 9`, `--abuse off`
//! including the 3.5 per-source floors): [`Harness::new_live`] adds forged
//! HELLOs on real ticket ids, reconnects with arbitrary client times and
//! moves to other sources; [`LobbyHarness`] drives the lobby with arbitrary
//! request programs and raw lines; [`VoiceHarness`] drives the voice hub.
//! `tests/fuzz_live.rs` runs them under proptest; `fuzz/` holds the libFuzzer
//! targets (hand-driven build, `fuzz/README.md`).

use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use crate::client::{Client, ClientConfig};
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::relay::{LPolicy, Relay, RelayConfig};

/// The live unit's relay flags (`blt2-server --party on --k1 on --hostmig on
/// --voice on --abuse off --l-max 9 --late-fill on --slow-mark on`), as the
/// binary applies them (`bin/blt2-server.rs`), dedicated mode.
pub fn live_relay_config() -> RelayConfig {
    let mut rc = RelayConfig::dedicated();
    rc.party = true;
    rc.k1_statue = true;
    rc.host_statue = true;
    rc.late_fill = true;
    rc.slow_mark = true;
    rc.tick_log = true; // --slow-mark needs the tick log (on by default in the binary)
    rc.l_policy = LPolicy::auto(9);
    rc.strict = false;
    let mut l = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    let mut v = crate::voice::hub::HubConfig::default();
    crate::abuse::permissive(&mut l, &mut rc, &mut v);
    rc
}

/// The live unit's lobby flags: dedicated, party, hostmig, LCAP with bound 9,
/// bets, `--abuse off` (with the 3.5 floors). Loopback is NOT exempt, so the
/// per-source caps hold for the harness's sources.
pub fn live_lobby_config() -> crate::lobby::LobbyConfig {
    let mut l = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    let mut rc = live_relay_config();
    let mut v = crate::voice::hub::HubConfig::default();
    l.party = true;
    l.hostmig = true;
    l.lcap = true;
    l.l_max_bound = 9;
    l.bets = true;
    l.rate_exempt_loopback = false;
    crate::abuse::permissive(&mut l, &mut rc, &mut v);
    l
}

/// The live unit's voice hub (`--voice on --voice-talkers 7 --abuse off`).
pub fn live_hub_config() -> crate::voice::hub::HubConfig {
    let mut l = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    let mut rc = RelayConfig::dedicated();
    let mut v = crate::voice::hub::HubConfig { hello_future_ms: crate::relay::HELLO_FUTURE_MS, ..crate::voice::hub::HubConfig::server_default() };
    crate::abuse::permissive(&mut l, &mut rc, &mut v);
    v
}

const SECRET: &[u8] = b"fuzz harness secret";

pub struct Harness {
    pub relay: Relay,
    pub clients: Vec<Client>,
    pub addrs: Vec<SocketAddr>,
    pub now: u64,
    captured: Vec<(usize, Vec<u8>)>,
    /// SEC-5: the live unit's flags and the extra operations
    live: bool,
}

fn addr(i: usize, gen: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 1, 0, i as u8 + 1)), 30000 + gen)
}

impl Harness {
    pub fn new(seed: u64) -> Self {
        let mut rc = RelayConfig::dedicated();
        rc.l_policy = LPolicy::Fixed(3);
        rc.strict = false;
        Self::with_config(seed, rc, false)
    }

    /// The same room with the live unit's flags ([`live_relay_config`]).
    pub fn new_live(seed: u64) -> Self {
        Self::with_config(seed, live_relay_config(), true)
    }

    fn with_config(seed: u64, rc: RelayConfig, live: bool) -> Self {
        let mut relay = Relay::new_seeded(rc, seed);
        let now = 1_000_000;
        let members: Vec<(Ticket, u8, u8)> = (0..8u8)
            .map(|s| (Ticket::dev(SECRET, "FUZZ", s), s, if s == 0 { 0 } else { 1 }))
            .collect();
        relay.open_room(now, "FUZZ", &members, 600_000_000, true);
        let clients: Vec<Client> = (0..8u8)
            .map(|s| {
                let mut c = ClientConfig::new(Ticket::dev(SECRET, "FUZZ", s), 0x5000 + s as u64, 1_000 + s as u64);
                c.mac = [0, 9, 0xBF, 0, 0, s];
                Client::new(c)
            })
            .collect();
        let addrs = (0..8).map(|i| addr(i, 0)).collect();
        let mut h = Harness {
            relay,
            clients,
            addrs,
            now,
            captured: Vec::new(),
            live,
        };
        for _ in 0..4 {
            h.pump();
            h.now += 1_000;
        }
        h
    }

    /// One exchange round: clients -> relay -> clients.
    pub fn pump(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            for d in self.clients[i].poll(now) {
                if self.captured.len() < 64 {
                    self.captured.push((i, d.clone()));
                }
                self.relay.on_datagram(now, self.addrs[i], &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
                self.clients[i].on_datagram(now, &o.bytes);
                let _ = self.clients[i].take_events();
            }
        }
    }

    /// Interpret `data` as a sequence of operations.
    pub fn run(&mut self, data: &[u8]) {
        let mut i = 0usize;
        let take = |i: &mut usize, n: usize| -> &[u8] {
            let s = (*i).min(data.len());
            let e = (s + n).min(data.len());
            *i = e;
            &data[s..e]
        };
        let mut steps = 0;
        while i < data.len() && steps < 256 {
            steps += 1;
            let op = data[i];
            i += 1;
            let who = (take(&mut i, 1).first().copied().unwrap_or(0) as usize) % 8;
            match if self.live { op % 12 } else { op % 9 } {
                0 => {
                    // unauthenticated bytes from an off-path address
                    let n = take(&mut i, 1).first().copied().unwrap_or(0) as usize * 5;
                    let b = take(&mut i, n).to_vec();
                    self.relay.on_datagram(self.now, addr(100, 1), &b);
                }
                1 => {
                    // authenticated datagram with arbitrary record bytes
                    let n = take(&mut i, 1).first().copied().unwrap_or(0) as usize * 5;
                    let b = take(&mut i, n).to_vec();
                    let d = self.clients[who].link_mut().build_raw(self.now, &b);
                    self.relay.on_datagram(self.now, self.addrs[who], &d);
                }
                2 => {
                    // records accepted by the strict decoder, sent properly
                    let n = take(&mut i, 1).first().copied().unwrap_or(0) as usize * 4;
                    let b = take(&mut i, n).to_vec();
                    if let Ok(frames) = parse_records(&b) {
                        for f in frames {
                            if f.rseq.is_some() {
                                self.clients[who].send_r(&f.rec, false);
                            } else {
                                self.clients[who].send_u(&f.rec);
                            }
                        }
                    }
                    self.pump();
                }
                3 => {
                    let dt = take(&mut i, 1).first().copied().unwrap_or(0) as u64;
                    self.now += dt * dt * 100 + 1;
                    self.pump();
                }
                4 => {
                    self.clients[who].frame();
                    self.pump();
                }
                5 => {
                    // replay a captured datagram from its own or another address
                    if !self.captured.is_empty() {
                        let k = who % self.captured.len();
                        let (src, d) = self.captured[k].clone();
                        let a = if op & 0x10 != 0 { addr(50, 2) } else { self.addrs[src] };
                        self.relay.on_datagram(self.now, a, &d);
                    }
                }
                6 => {
                    // NAT rebinding
                    let g = take(&mut i, 1).first().copied().unwrap_or(0) as u16;
                    self.addrs[who] = addr(who, 1 + g);
                }
                7 => {
                    // a structured probe of each record type from this station
                    let k = take(&mut i, 1).first().copied().unwrap_or(0);
                    let recs = crate::vectors::sample_records();
                    let (_, _, rs, rec) = recs[k as usize % recs.len()].clone();
                    if rs.is_some() {
                        self.clients[who].send_r(&rec, false);
                    } else {
                        self.clients[who].send_u(&rec);
                    }
                    self.pump();
                }
                9 => {
                    // SEC1-15: a forged HELLO naming a real ticket id (wrong secret), from an attacker address
                    let b = take(&mut i, 12).to_vec();
                    let g = |k: usize| b.get(k).copied().unwrap_or(0);
                    let real = Ticket::dev(SECRET, "FUZZ", who as u8);
                    let forged = Ticket { id: real.id, secret: [g(0); 32] };
                    let sid = u64::from_le_bytes([g(1), g(2), g(3), g(4), g(5), g(6), 0, 1]);
                    let keys = forged.session_keys(sid);
                    let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
                    let hello = Hello { proto: PROTO_VERSION, ticket_id: real.id, mac: [0; 6], build_hash: [0; 8], rom_sha1: [0; 20], client_time_ms: g(7) as u64 };
                    let d = build_hello(&h, &hello, &keys.c2s);
                    let src = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 2, g(8), g(9).max(1))), 1024 + g(10) as u16);
                    self.relay.on_datagram(self.now, src, &d);
                }
                10 => {
                    // SEC1-12: the real holder reconnects (new session id) with a client time from the input:
                    // now, a few minutes off, or far in the future
                    let b = take(&mut i, 3).to_vec();
                    let g = |k: usize| b.get(k).copied().unwrap_or(0) as u64;
                    let base = crate::util::unix_ms();
                    let t = match g(0) % 4 {
                        0 => base,
                        1 => base + g(1) * 1_000,
                        2 => base + g(1) * g(2) * 100_000_000,
                        _ => g(1) * g(2),
                    };
                    let mut c = ClientConfig::new(Ticket::dev(SECRET, "FUZZ", who as u8), 0x7000 + (self.now ^ g(1)) % 0xFFFF, t);
                    c.mac = [0, 9, 0xBF, 0, 0, who as u8];
                    self.clients[who] = Client::new(c);
                    self.pump();
                }
                11 => {
                    // path: a datagram of this station from another IP (spoofed source) or another port
                    if !self.captured.is_empty() {
                        let k = who % self.captured.len();
                        let (src, d) = self.captured[k].clone();
                        let a = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 3, who as u8, 1)), 2000 + op as u16);
                        let _ = src;
                        self.relay.on_datagram(self.now, a, &d);
                    }
                }
                _ => {
                    // HELLO with arbitrary fields
                    let b = take(&mut i, 64).to_vec();
                    let mut d = vec![0u8; HELLO_LEN];
                    d[..2].copy_from_slice(&MAGIC.to_le_bytes());
                    d[2] = VERSION;
                    d[3] = KIND_HELLO;
                    let n = b.len().min(HELLO_LEN - 4);
                    d[4..4 + n].copy_from_slice(&b[..n]);
                    self.relay.on_datagram(self.now, addr(60, 3), &d);
                }
            }
            self.relay.poll(self.now);
            self.relay.flush(self.now);
            let _ = self.relay.take_out();
        }
        // invariants that must hold whatever happened
        let snap = self.relay.snapshot();
        assert!(snap.sessions <= 8 * snap.rooms.max(1));
        for r in &snap.per_room {
            assert!(r.associated <= 7);
            if let Some(a) = &r.ds_asserts {
                // asserts may fire for adversarial input; they must halt
                if a.total() > 0 {
                    assert!(r.ds_halted || r.ds_epoch.is_none());
                }
            }
        }
    }
}

/// A cursor over the input bytes (shorter reads at the end, never a panic).
struct Cur<'a> {
    d: &'a [u8],
    i: usize,
}

impl<'a> Cur<'a> {
    fn more(&self) -> bool {
        self.i < self.d.len()
    }
    fn take(&mut self, n: usize) -> Vec<u8> {
        let s = self.i.min(self.d.len());
        let e = (s + n).min(self.d.len());
        self.i = e;
        self.d[s..e].to_vec()
    }
}

/// SEC-5: the lobby with the live unit's flags, driven by a byte program of
/// requests (structured, with the tokens the lobby handed out) and raw lines
/// (arbitrary bytes through the same JSON parse `handle_conn` uses).
pub struct LobbyHarness {
    /// SEC-8: the rooms the harness made private
    private_rooms: std::collections::HashSet<String>,
    pub lobby: crate::lobby::Lobby,
    /// seats we hold: (source, room, slot, token)
    seats: Vec<(IpAddr, String, u8, String)>,
}

impl LobbyHarness {
    pub fn new() -> Self {
        LobbyHarness { lobby: crate::lobby::Lobby::new(live_lobby_config(), None), seats: Vec::new(), private_rooms: Default::default() }
    }

    fn src(k: u8) -> IpAddr {
        // 6 sources: more than the per-source floors allow in total, so the caps are reached
        IpAddr::V4(Ipv4Addr::new(198, 51, 100, 1 + (k % 6)))
    }

    pub fn run(&mut self, data: &[u8]) {
        use crate::proto::lobby::*;
        let mut c = Cur { d: data, i: 0 };
        let mut steps = 0;
        while c.more() && steps < 400 {
            steps += 1;
            let h = c.take(3);
            let (op, who, arg) = (h.first().copied().unwrap_or(0), h.get(1).copied().unwrap_or(0), h.get(2).copied().unwrap_or(0));
            let src = Self::src(who);
            let seat = if self.seats.is_empty() { None } else { Some(self.seats[arg as usize % self.seats.len()].clone()) };
            let (room, slot, tok) = match &seat {
                Some((_, r, s, t)) => (r.clone(), *s, if who & 0x40 != 0 { None } else { Some(t.clone()) }),
                None => ("ODA-001".to_string(), arg % 8, None),
            };
            let name = |b: &[u8]| String::from_utf8_lossy(b).into_owned();
            // SEC-8: private rooms and the kick. A request built here carries its extension fields through `handle_ext`.
            let mut ext = RequestExt::default();
            let req = match op % 17 {
                0 => ClientRequest::ListRooms,
                1 => ClientRequest::CreateRoom {
                    room_name: name(&c.take(arg as usize % 40)),
                    player_name: name(&c.take(arg as usize % 14)),
                    client_ip_override: (who & 0x80 != 0).then(|| name(&c.take(8))),
                    client_build: None,
                    net_proto: Some(2),
                },
                2 | 3 => ClientRequest::JoinRoom {
                    room_id: seat.as_ref().map(|s| s.1.clone()).unwrap_or_else(|| format!("ODA-{:03}", arg)),
                    player_name: name(&c.take(arg as usize % 14)),
                    client_ip_override: None,
                    client_build: None,
                    net_proto: Some(2),
                },
                4 | 5 => ClientRequest::PollRoom { room_id: room, slot, player_token: tok },
                6 => ClientRequest::SetReady { room_id: room, slot, ready: arg & 1 == 1, player_token: tok },
                7 => ClientRequest::SendChat { room_id: room, slot, message: name(&c.take(arg as usize % 150)), player_token: tok },
                8 => ClientRequest::StartGame { room_id: room, slot, player_token: tok },
                9 => ClientRequest::LeaveRoom { room_id: room, slot, player_token: tok },
                10 => ClientRequest::SetRoomOptions { room_id: room, slot, player_token: tok, l_max: Some(arg as u32 % 14), cush: None, turbo: None },
                11 => ClientRequest::SetLocalPlayers {
                    room_id: room,
                    slot,
                    player_token: tok,
                    players: (0..arg % 9)
                        .map(|k| LocalPlayerSpec { name: name(&c.take(6)), game_name: String::new(), color: Some(k) })
                        .collect(),
                },
                12 => ClientRequest::SetBet { room_id: room, slot, player_token: tok, rnd: Some(arg as u32), pick: Some(arg % 9), pts: Some(arg % 9), alive: Some(arg), at: if arg & 1 != 0 { Some(arg as u32 * 37) } else { None } },
                // SEC-8: a private room
                14 => {
                    ext.private = true;
                    ClientRequest::CreateRoom { room_name: name(&c.take(arg as usize % 40)), player_name: name(&c.take(arg as usize % 14)), client_ip_override: None, client_build: None, net_proto: Some(2) }
                }
                // SEC-8: a join with a code that cannot be the room's (shorter than the 6 symbols, or an odd character)
                15 => {
                    ext.code = Some(name(&c.take(arg as usize % 6)));
                    ClientRequest::JoinRoom {
                        room_id: seat.as_ref().map(|s| s.1.clone()).unwrap_or_else(|| format!("ODA-{:03}", arg)),
                        player_name: name(&c.take(arg as usize % 14)),
                        client_ip_override: None,
                        client_build: None,
                        net_proto: Some(2),
                    }
                }
                // SEC-8: the kick, with whatever token and target the bytes give
                16 => ClientRequest::KickPlayer { room_id: room, slot, player_token: tok, target: arg % 10 },
                _ => {
                    // a raw line, as handle_conn parses it
                    let line = c.take(arg as usize % 120);
                    if let Ok(r) = serde_json::from_slice::<ClientRequest>(&line) {
                        let _ = self.lobby.handle(r, src);
                    }
                    continue;
                }
            };
            let was_create = matches!(req, ClientRequest::CreateRoom { .. });
            let was_leave = matches!(req, ClientRequest::LeaveRoom { .. });
            let wrong_code_join = op % 17 == 15;
            let join_room_id = if let ClientRequest::JoinRoom { room_id, .. } = &req { Some(room_id.clone()) } else { None };
            let resp = self.lobby.handle_ext(req, ext.clone(), src);
            // SEC-8: the invariant of a private room: a code of fewer than 6 symbols never seats anybody in it
            if let (true, ServerResponse::JoinedRoom { room, .. }) = (wrong_code_join, &resp) {
                let ext_resp = self.lobby.extend(resp.clone());
                let _ = ext_resp;
                assert!(!self.private_rooms.contains(&room.room_id) || ext.code.as_deref().map_or(false, |c| crate::lobby::lobby_private::norm_code(c).len() == 6),
                        "a wrong code joined private room {:?} / {:?}", room.room_id, join_room_id);
            }
            if let (true, ServerResponse::JoinedRoom { room, .. }) = (ext.private, &resp) {
                self.private_rooms.insert(room.room_id.clone());
            }
            match resp {
                ServerResponse::JoinedRoom { assigned_slot, room, player_token: Some(t) } => {
                    let _ = was_create;
                    self.seats.push((src, room.room_id, assigned_slot, t));
                }
                ServerResponse::LeftRoom if was_leave => {
                    if let Some((_, r, s, _)) = &seat {
                        self.seats.retain(|x| !(&x.1 == r && x.2 == *s));
                    }
                }
                _ => {}
            }
            self.lobby.tick();
            // invariants: the global room cap, and the per-source seat floor of `--abuse off`
            assert!(self.lobby.room_count() <= self.lobby.cfg.max_rooms);
            let mut per: std::collections::HashMap<IpAddr, usize> = std::collections::HashMap::new();
            for (ip, ..) in &self.seats {
                *per.entry(*ip).or_default() += 1;
            }
            for (ip, n) in per {
                assert!(n <= crate::abuse::OFF_PLAYERS_PER_IP, "{} holds {} seats", ip, n);
            }
        }
    }
}

impl Default for LobbyHarness {
    fn default() -> Self {
        Self::new()
    }
}

/// SEC-5: the voice hub with the live unit's flags: members with tokens,
/// authenticated clients plus attacker datagrams, moves to other sources.
pub struct VoiceHarness {
    pub hub: crate::voice::hub::VoiceHub,
    clients: Vec<crate::voice::client::VoiceClient>,
    addrs: Vec<SocketAddr>,
    heard: std::collections::HashSet<SocketAddr>,
    pub now: u64,
}

impl VoiceHarness {
    pub fn new() -> Self {
        let mut hub = crate::voice::hub::VoiceHub::new(live_hub_config());
        let members: Vec<(u8, String)> = (0..8u8).map(|s| (s, format!("tok{:02}", s))).collect();
        hub.on_cmd(0, crate::voice::hub::VoiceCmd::Room { room_id: "ODA-1".into(), members });
        let clients = (0..8u8)
            .map(|s| crate::voice::client::VoiceClient::new(&format!("tok{:02}", s), "ODA-1", s, 100 + s as u64, crate::util::unix_ms()))
            .collect();
        let addrs: Vec<SocketAddr> = (0..8).map(|i| addr(i, 0)).collect();
        let mut v = VoiceHarness { hub, clients, addrs, heard: Default::default(), now: 1_000_000 };
        for i in 0..8 {
            let d = v.clients[i].hello(v.now);
            v.send(i, v.addrs[i], d);
        }
        v
    }

    fn send(&mut self, _who: usize, src: SocketAddr, d: Vec<u8>) {
        self.heard.insert(src);
        self.hub.on_datagram(self.now, src, &d);
        // SEC1-14: nothing is ever sent to an address that never sent a datagram (no blind reflection)
        for o in self.hub.take_out() {
            assert!(self.heard.contains(&o.dst), "datagram to {} which never sent one", o.dst);
        }
    }

    pub fn run(&mut self, data: &[u8]) {
        let mut c = Cur { d: data, i: 0 };
        let mut steps = 0;
        while c.more() && steps < 400 {
            steps += 1;
            let h = c.take(3);
            let (op, who, arg) = (h.first().copied().unwrap_or(0), h.get(1).copied().unwrap_or(0) as usize % 8, h.get(2).copied().unwrap_or(0));
            let a = self.addrs[who];
            match op % 9 {
                0 => {
                    let b = c.take(arg as usize * 3);
                    self.send(who, addr(100, arg as u16), b);
                }
                1 => {
                    let d = self.clients[who].frame(self.now, arg as u32, if arg & 1 == 0 { crate::voice::frame_flag::START } else { 0 }, arg, &[arg; 40]);
                    self.send(who, a, d);
                }
                2 => {
                    let d = self.clients[who].ping(arg as u32, arg & 1 == 1);
                    self.send(who, a, d);
                }
                3 => {
                    // the same station from another IP (spoofed), or another port
                    let src = if arg & 1 == 0 {
                        SocketAddr::new(IpAddr::V4(Ipv4Addr::new(203, 0, 113, arg)), 4000 + who as u16)
                    } else {
                        SocketAddr::new(a.ip(), 5000 + arg as u16)
                    };
                    let d = self.clients[who].ping(arg as u32, false);
                    self.send(who, src, d);
                }
                4 => {
                    let d = self.clients[who].frame(self.now, arg as u32, 0, arg, &[7; 60]);
                    let src = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(203, 0, 113, arg)), 4000 + who as u16);
                    self.send(who, src, d);
                }
                5 => {
                    let dt = arg as u64 * arg as u64 * 1_000;
                    self.now += dt + 1;
                    self.hub.poll(self.now);
                }
                6 => {
                    // a reconnect with a client time from the input (SEC1-12)
                    let base = crate::util::unix_ms();
                    let t = if arg & 1 == 0 { base + arg as u64 * 1_000 } else { base + arg as u64 * 10_000_000 };
                    self.clients[who] = crate::voice::client::VoiceClient::new(&format!("tok{:02}", who), "ODA-1", who as u8, 500 + self.now % 9_999, t);
                    let d = self.clients[who].hello(self.now);
                    self.send(who, a, d);
                }
                7 => {
                    let d = self.clients[who].hello(self.now);
                    let src = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(203, 0, 113, arg)), 4000);
                    self.send(who, src, d);
                }
                _ => {
                    let b = c.take(40);
                    self.send(who, a, b);
                }
            }
        }
        assert!(self.hub.session_count() <= 8 + 1024);
    }
}

impl Default for VoiceHarness {
    fn default() -> Self {
        Self::new()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn harness_establishes_sessions_and_reaches_state_machine() {
        let mut h = Harness::new(1);
        assert!(h.clients.iter().all(|c| c.is_established()));
        assert_eq!(h.relay.session_count(), 8);
        // parent starts BSS (record 7 / sample "parent_state"), children
        // send their sample records, time advances.
        let recs = crate::vectors::sample_records();
        let ps = recs.iter().position(|r| r.0 == "parent_state").unwrap() as u8;
        let rq = recs.iter().position(|r| r.0 == "assoc_req").unwrap() as u8;
        let prog = [7u8, 0, ps, 3, 0, 20, 7, 3, rq, 3, 0, 30, 7, 0, ps, 4, 2, 3, 0, 50];
        h.run(&prog);
        let c = &h.relay.counters;
        assert!(c.rx_dgrams > 20);
        assert!(c.assoc_req >= 1, "{:?}", c);
    }
}
