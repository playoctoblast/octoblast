//! The voice hub: sans-IO state of the server's voice forwarding (V3-VOICE).
//!
//! Drive it with [`VoiceHub::on_datagram`] for every voice datagram the
//! relay thread handed over, [`VoiceHub::on_cmd`] for the lobby's room
//! directory, [`VoiceHub::poll`] for timeouts; send what
//! [`VoiceHub::take_out`] returns. The IO shell is `server.rs` (its own
//! thread, so nothing here can delay the relay).
//!
//! What it does with a frame: authenticate (per-session keys from the
//! member's lobby token), check the member's caps (packets and bytes per
//! second), the room's speaker cap (at most `max_speakers` members talking
//! at once) and the room's and server's egress caps, then forward one copy
//! to each other member with a live voice session, sealed with that
//! member's key. Nothing is kept after the forward: no mixing, no
//! recording, no buffer of past frames.
//!
//! Unauthenticated datagrams are dropped silently and cost O(1): an unknown
//! session id or room/slot is one hash lookup; HELLO key derivations are
//! rate-limited per source IP (fixed table) before the tag is checked.

use std::collections::HashMap;
use std::net::SocketAddr;

use serde::Serialize;

use super::*;
use crate::util::RateTable;

#[derive(Clone, Debug)]
pub struct HubConfig {
    /// Per member: sustained datagram bytes per second, as kbit/s (Opus at
    /// 24 kbps with headers is ~40 kbps; 64 leaves headroom).
    pub member_kbps: u32,
    /// Per member: datagrams per second (a 20 ms frame stream is 50).
    pub member_pps: f64,
    /// Members of one room heard at the same time; a further speaker's
    /// frames are dropped until one stops.
    pub max_speakers: u8,
    /// Per room: forwarded bytes per second, as kbit/s (4 speakers x 7
    /// listeners x 40 kbps = 1.1 Mbps; 2048 caps a room at 2 Mbps).
    pub room_kbps: u32,
    /// Whole server: forwarded bytes per second, as kbit/s.
    pub global_kbps: u32,
    pub max_sessions: usize,
    /// A session that sent nothing for this long is dropped (clients ping
    /// every 2 s).
    pub session_timeout_us: u64,
    /// A member counts as talking this long after its last audio frame.
    pub speaker_hold_us: u64,
    /// v3 public server: HELLO key derivations per source (burst, refill
    /// per second), before the tag is checked. `blt2-server` sets them from
    /// the relay's own `--hello-burst` / `--hello-rate`, so one flag pair
    /// bounds both HELLO paths of the port; the source is
    /// `util::limit_key` (an IPv6 address counts as its /64).
    pub hello_burst: f64,
    pub hello_per_s: f64,
    /// SEC1-12 / SEC5-REV-1: a HELLO whose `client_time_ms` is more than this
    /// many ms ahead of the server's clock is refused (REJECT STALE). 0 = off
    /// (the default and LAN mode: the host's own clock is often wrong);
    /// `blt2-server --mode dedicated` sets [`crate::relay::HELLO_FUTURE_MS`].
    pub hello_future_ms: u64,
}

/// [3.6 H-095] THE default number of members heard at once in a room, for every server the apps and the dedicated
/// unit run (ruling 153: 7). One place in Rust; the C++ twin is `kDefaultVoiceTalkers` in
/// `app20/lansrv/src/voice_talkers.h` (a test below keeps the two equal). `HubConfig::default()` itself keeps the
/// hub's old low-level 4 on purpose: the drift vectors (`app20/lansrv/vectors/voice_*.txt`) record it in their cfg
/// lines; a SERVER builds its hub with [`HubConfig::server_default`].
pub const DEFAULT_VOICE_TALKERS: u8 = 7;

impl HubConfig {
    /// The hub config of a server that was given no `--voice-talkers` / `--voice-speakers`: [`DEFAULT_VOICE_TALKERS`]
    /// talkers and the room egress cap that goes with them.
    pub fn server_default() -> Self {
        HubConfig {
            max_speakers: DEFAULT_VOICE_TALKERS,
            room_kbps: room_kbps_for_speakers(DEFAULT_VOICE_TALKERS),
            ..HubConfig::default()
        }
    }
}

impl Default for HubConfig {
    fn default() -> Self {
        HubConfig {
            member_kbps: 64,
            member_pps: 60.0,
            max_speakers: 4,
            room_kbps: 2048,
            global_kbps: 32 * 1024,
            max_sessions: 1024,
            session_timeout_us: 15_000_000,
            speaker_hold_us: 400_000,
            hello_burst: 20.0,
            hello_per_s: 10.0,
            hello_future_ms: 0,
        }
    }
}

/// v3.1 VOICE8: the room egress cap that goes with a talker cap when the
/// operator gives no `--voice-room-kbps`: 512 kbit/s per talker, never
/// below the 2048 default (so 1..4 talkers keep it). 7 talkers x 7
/// listeners at Opus 24 kbps forward ~1.9 Mbit/s (98-byte datagrams), so
/// the 4-talker cap would cut them at the first louder spurt.
pub fn room_kbps_for_speakers(speakers: u8) -> u32 {
    (512 * speakers as u32).max(HubConfig::default().room_kbps)
}

/// From the lobby (server.rs routes these to the voice thread).
#[derive(Clone, Debug)]
pub enum VoiceCmd {
    /// The full list of a room's seated real players and their lobby tokens.
    Room { room_id: String, members: Vec<(u8, String)> },
    CloseRoom(String),
}

#[derive(Clone, Debug, Default, Serialize)]
pub struct VoiceCounters {
    pub rx_dgrams: u64,
    pub rx_bytes: u64,
    pub tx_dgrams: u64,
    pub tx_bytes: u64,
    pub frames_in: u64,
    pub frames_fwd: u64,
    pub drop_bad: u64,
    pub drop_unknown: u64,
    pub drop_bad_tag: u64,
    pub drop_replayed: u64,
    pub drop_hello_rate: u64,
    /// SEC1-14: a datagram from another IP while the session's address was
    /// heard from within [`PATH_SILENCE_US`] (not adopted), and forwarded
    /// audio held back by the 3x budget of an unvalidated path.
    pub drop_path: u64,
    pub drop_member_cap: u64,
    pub drop_speaker_cap: u64,
    pub drop_room_cap: u64,
    pub drop_global_cap: u64,
    pub drop_queue_full: u64,
    pub sessions_created: u64,
    pub sessions_replaced: u64,
    pub sessions_timed_out: u64,
    pub sessions_removed: u64,
    pub rejects: u64,
}

#[derive(Clone, Debug, Default, Serialize)]
pub struct VoiceSnapshot {
    pub counters: VoiceCounters,
    pub sessions: usize,
    pub rooms: usize,
    /// CPU time the voice thread spent handling datagrams (IO shell).
    pub proc_ns_total: u64,
    pub proc_dgrams: u64,
}

pub struct Out {
    pub dst: SocketAddr,
    pub bytes: Vec<u8>,
}

/// SEC1-14: another IP may take over a session's address only when the
/// current one has been silent this long (clients ping every 2 s).
pub const PATH_SILENCE_US: u64 = 4_000_000;
/// SEC1-14: forwarded audio to an address the session moved to (another IP)
/// is limited to this many times the bytes received from it, until the path
/// counts as validated ([`PATH_VALIDATE_DGRAMS`] authenticated datagrams
/// over [`PATH_VALIDATE_US`]).
pub const PATH_BUDGET_X: u64 = 3;
pub const PATH_VALIDATE_DGRAMS: u32 = 8;
pub const PATH_VALIDATE_US: u64 = 5_000_000;

/// SEC1-14: the state of a session's current address.
#[derive(Clone, Copy, Debug)]
struct VPath {
    /// false right after a move to another IP
    validated: bool,
    bytes_in: u64,
    bytes_out: u64,
    dgrams: u32,
    since_us: u64,
}

impl VPath {
    fn validated() -> Self {
        VPath { validated: true, bytes_in: 0, bytes_out: 0, dgrams: 0, since_us: 0 }
    }
}

struct Session {
    room_id: String,
    slot: u8,
    addr: SocketAddr,
    /// SEC1-14: when an authenticated datagram last came from `addr`
    addr_rx_us: u64,
    path: VPath,
    keys: Keys,
    rx: ReplayWindow,
    tx_seq: u32,
    last_rx_us: u64,
    pkts: (f64, u64),
    bytes: (f64, u64),
}

#[derive(Default)]
struct Room {
    tokens: [Option<String>; 8],
    sessions: [Option<u64>; 8],
    /// last audio frame forwarded per slot (0 = none / talk spurt ended)
    talk_us: [u64; 8],
    /// the newest accepted client_time of each seat (stale HELLO check)
    last_client_ms: [u64; 8],
    egress: (f64, u64),
    /// 3.6 G-ONE-CIKAN: who talks (bit = slot) as [`VoiceHub::take_talk`] last reported it
    talk_rep: u8,
}

/// Size of the fixed per-source HELLO table (memory does not grow with
/// the number of sources).
pub const HELLO_RATE_SLOTS: usize = 4096;

pub struct VoiceHub {
    pub cfg: HubConfig,
    rooms: HashMap<String, Room>,
    sessions: HashMap<u64, Session>,
    hello_rate: RateTable,
    global: (f64, u64),
    pub counters: VoiceCounters,
    out: Vec<Out>,
    /// SEC-3: the s2c seq base of the next new session (steps of 2^20 in the
    /// low quarter): a session id seen before (a replayed HELLO after its
    /// session ended) never repeats a (key, nonce); REJECTs count from 2^31.
    next_seq_base: u32,
    /// 3.6 G-ONE-CIKAN: rooms closed while someone talked (their last report is "nobody")
    talk_closed: Vec<(String, u8)>,
}

/// SEC-3: the s2c seq base step between two new sessions of one hub.
pub const SEQ_BASE_STEP: u32 = 1 << 20;

/// Byte token bucket `(tokens, last_us)` starting full: take `n` if there
/// are that many.
fn take_bytes(b: &mut (f64, u64), now: u64, burst: f64, per_s: f64, n: usize) -> bool {
    if b.1 == 0 {
        b.0 = burst;
    } else {
        let dt = now.saturating_sub(b.1) as f64 / 1e6;
        b.0 = (b.0 + dt * per_s).min(burst);
    }
    b.1 = now.max(1);
    if b.0 >= n as f64 {
        b.0 -= n as f64;
        true
    } else {
        false
    }
}

impl VoiceHub {
    pub fn new(cfg: HubConfig) -> Self {
        VoiceHub {
            rooms: HashMap::new(),
            sessions: HashMap::new(),
            hello_rate: RateTable::new(HELLO_RATE_SLOTS, cfg.hello_burst.max(1.0), cfg.hello_per_s.max(0.0)),
            global: (0.0, 0),
            next_seq_base: 0,
            talk_closed: Vec::new(),
            counters: VoiceCounters::default(),
            out: Vec::new(),
            cfg,
        }
    }

    pub fn take_out(&mut self) -> Vec<Out> {
        std::mem::take(&mut self.out)
    }

    pub fn snapshot(&self) -> VoiceSnapshot {
        VoiceSnapshot {
            counters: self.counters.clone(),
            sessions: self.sessions.len(),
            rooms: self.rooms.len(),
            proc_ns_total: 0,
            proc_dgrams: 0,
        }
    }

    pub fn session_count(&self) -> usize {
        self.sessions.len()
    }

    fn members_bitmap(room: &Room) -> u8 {
        let mut m = 0u8;
        for (s, id) in room.sessions.iter().enumerate() {
            if id.is_some() {
                m |= 1 << s;
            }
        }
        m
    }

    fn talking_bitmap(&self, room: &Room, now: u64) -> u8 {
        Self::talking_of(room, now, self.cfg.speaker_hold_us)
    }

    fn talking_of(room: &Room, now: u64, hold_us: u64) -> u8 {
        let mut m = 0u8;
        for s in 0..8 {
            if room.talk_us[s] != 0 && now.saturating_sub(room.talk_us[s]) < hold_us {
                m |= 1 << s;
            }
        }
        m
    }

    /// 3.6 G-ONE-CIKAN (`docs/v36/G-ONE-CIKAN-1.md`): the rooms whose talkers changed since the last call, as
    /// (lobby room id, slots talking now: bit = slot). A seat talks while its audio is forwarded (the same rule as the
    /// speaker cap: the last frame less than `speaker_hold_us` ago, no END since); a session that goes, or a room that
    /// closes, stops talking. Only who and when: the relay marks the server's replay of the room's match with it.
    pub fn take_talk(&mut self, now: u64) -> Vec<(String, u8)> {
        let mut v = std::mem::take(&mut self.talk_closed);
        let hold = self.cfg.speaker_hold_us;
        for (id, r) in self.rooms.iter_mut() {
            let m = Self::talking_of(r, now, hold);
            if m != r.talk_rep {
                r.talk_rep = m;
                v.push((id.clone(), m));
            }
        }
        v
    }

    fn send(&mut self, id: u64, kind_: u8, body: &[u8]) {
        if let Some(s) = self.sessions.get_mut(&id) {
            // SEC1-14: forwarded audio to an unvalidated path (the session moved to
            // another IP): at most 3x what that path sent; WELCOME / PONG / BYE answer
            // one datagram each and stay
            if !s.path.validated && kind_ == kind::FRAME_FWD {
                let n = (HDR_LEN + body.len() + TAG_LEN) as u64;
                if s.path.bytes_out + n > PATH_BUDGET_X * s.path.bytes_in {
                    self.counters.drop_path += 1;
                    return;
                }
                s.path.bytes_out += n;
            }
            // SEC-3: no wrap and never into the REJECT half (a repeated nonce); the session ends by silence
            if s.tx_seq >= 0x7FFF_FFFF {
                return;
            }
            s.tx_seq += 1;
            let d = seal(kind_, id, s.tx_seq, body, &s.keys.s2c);
            self.counters.tx_dgrams += 1;
            self.counters.tx_bytes += d.len() as u64;
            self.out.push(Out { dst: s.addr, bytes: d });
        }
    }

    /// Remove a session (and its seat link); `bye` sends it a BYE first.
    fn drop_session(&mut self, id: u64, bye: Option<u8>) {
        if let Some(code) = bye {
            self.send(id, kind::BYE, &code_body(code));
        }
        if let Some(s) = self.sessions.remove(&id) {
            if let Some(r) = self.rooms.get_mut(&s.room_id) {
                if r.sessions[s.slot as usize] == Some(id) {
                    r.sessions[s.slot as usize] = None;
                    r.talk_us[s.slot as usize] = 0;
                }
            }
        }
    }

    pub fn on_cmd(&mut self, _now: u64, cmd: VoiceCmd) {
        match cmd {
            VoiceCmd::Room { room_id, members } => {
                let mut want: [Option<String>; 8] = Default::default();
                for (slot, tok) in members {
                    if (slot as usize) < 8 && !tok.is_empty() {
                        want[slot as usize] = Some(tok);
                    }
                }
                let room = self.rooms.entry(room_id.clone()).or_default();
                let mut gone = Vec::new();
                for s in 0..8 {
                    if room.tokens[s] != want[s] {
                        if let Some(id) = room.sessions[s] {
                            gone.push(id);
                        }
                        room.last_client_ms[s] = 0;
                    }
                }
                room.tokens = want;
                for id in gone {
                    self.counters.sessions_removed += 1;
                    self.drop_session(id, Some(bye::REMOVED));
                }
            }
            VoiceCmd::CloseRoom(room_id) => {
                if let Some(room) = self.rooms.get(&room_id) {
                    let ids: Vec<u64> = room.sessions.iter().flatten().copied().collect();
                    for id in ids {
                        self.counters.sessions_removed += 1;
                        self.drop_session(id, Some(bye::REMOVED));
                    }
                }
                if let Some(r) = self.rooms.remove(&room_id) {
                    if r.talk_rep != 0 {
                        self.talk_closed.push((room_id, 0));
                    }
                }
            }
        }
    }

    pub fn poll(&mut self, now: u64) {
        let timeout = self.cfg.session_timeout_us;
        let dead: Vec<u64> = self
            .sessions
            .iter()
            .filter(|(_, s)| now.saturating_sub(s.last_rx_us) > timeout)
            .map(|(id, _)| *id)
            .collect();
        for id in dead {
            self.counters.sessions_timed_out += 1;
            self.drop_session(id, None);
        }
    }

    pub fn on_datagram(&mut self, now: u64, src: SocketAddr, d: &[u8]) {
        self.counters.rx_dgrams += 1;
        self.counters.rx_bytes += d.len() as u64;
        let Some(h) = parse_header(d) else {
            self.counters.drop_bad += 1;
            return;
        };
        if h.kind == kind::HELLO {
            self.on_hello(now, src, d, h);
            return;
        }
        // every other kind belongs to a live session
        let Some(s) = self.sessions.get_mut(&h.session_id) else {
            self.counters.drop_unknown += 1;
            return;
        };
        if !s.rx.check(h.seq) {
            self.counters.drop_replayed += 1;
            return;
        }
        // SEC-3 (B2V/2): the body is read only from the opened copy
        let Some(plain) = open(d, &s.keys.c2s) else {
            self.counters.drop_bad_tag += 1;
            return;
        };
        let newest = s.rx.commit(h.seq);
        if !Self::note_path(&mut self.counters, s, now, src, newest, d.len()) {
            return;
        }
        s.last_rx_us = now;
        let d: &[u8] = &plain;
        match h.kind {
            kind::FRAME => self.on_frame(now, h.session_id, d),
            kind::PING => {
                let Some((nonce, _)) = decode_ping(body(d)) else {
                    self.counters.drop_bad += 1;
                    return;
                };
                let (members, talking) = match self.sessions.get(&h.session_id).and_then(|s| self.rooms.get(&s.room_id)) {
                    Some(r) => (Self::members_bitmap(r), self.talking_bitmap(r, now)),
                    None => (0, 0),
                };
                self.send(h.session_id, kind::PONG, &pong_body(nonce, members, talking));
            }
            kind::BYE => self.drop_session(h.session_id, None),
            _ => self.counters.drop_bad += 1, // s2c kinds from a client
        }
    }

    /// SEC1-14: an authenticated datagram of the session came from `src`
    /// (`newest`: its seq was the newest so far). Returns false when it must
    /// be dropped (a move to another IP while the current address is alive).
    /// - the same address: counts toward validating an unvalidated path;
    /// - another port of the same IP (a NAT mapping moved): adopted, as before;
    /// - another IP: adopted only when the current address has been silent for
    ///   [`PATH_SILENCE_US`], then unvalidated (3x byte budget on forwarded audio);
    /// - an older datagram (not `newest`) never moves the session.
    fn note_path(c: &mut VoiceCounters, s: &mut Session, now: u64, src: SocketAddr, newest: bool, len: usize) -> bool {
        if src == s.addr {
            s.addr_rx_us = now;
            if !s.path.validated {
                s.path.bytes_in += len as u64;
                s.path.dgrams += 1;
                if s.path.dgrams >= PATH_VALIDATE_DGRAMS && now.saturating_sub(s.path.since_us) >= PATH_VALIDATE_US {
                    s.path.validated = true;
                }
            }
            return true;
        }
        if !newest {
            return true;
        }
        if src.ip() == s.addr.ip() {
            s.addr = src;
            s.addr_rx_us = now;
            return true;
        }
        if now.saturating_sub(s.addr_rx_us) < PATH_SILENCE_US {
            c.drop_path += 1;
            return false;
        }
        s.addr = src;
        s.addr_rx_us = now;
        s.path = VPath { validated: false, bytes_in: len as u64, bytes_out: 0, dgrams: 1, since_us: now };
        true
    }

    fn on_hello(&mut self, now: u64, src: SocketAddr, d: &[u8], h: Header) {
        let Some(hello) = Hello::decode(body(d)) else {
            self.counters.drop_bad += 1;
            return;
        };
        let slot = hello.slot as usize;
        let Some(token) = self.rooms.get(&hello.room_id).and_then(|r| r.tokens[slot].clone()) else {
            self.counters.drop_unknown += 1;
            return;
        };
        // a re-sent HELLO of the live session (its WELCOME was lost)
        if let Some(s) = self.sessions.get_mut(&h.session_id) {
            if s.room_id != hello.room_id || s.slot != hello.slot {
                self.counters.drop_bad += 1;
                return;
            }
            if !s.rx.check(h.seq) {
                self.counters.drop_replayed += 1;
                return;
            }
            if open(d, &s.keys.c2s).is_none() {
                self.counters.drop_bad_tag += 1;
                return;
            }
            let newest = s.rx.commit(h.seq);
            if !Self::note_path(&mut self.counters, s, now, src, newest, d.len()) {
                return;
            }
            s.last_rx_us = now;
            let w = self.welcome(&hello.room_id);
            self.send(h.session_id, kind::WELCOME, &w);
            return;
        }
        // v3 public server (F6): keyed as every other per-source table, an IPv6 source by its /64
        if !self.hello_rate.allow(now, crate::util::limit_key(src.ip())) {
            self.counters.drop_hello_rate += 1;
            return;
        }
        let k = keys(&token, &hello.room_id, hello.slot, h.session_id);
        if open(d, &k.c2s).is_none() {
            self.counters.drop_bad_tag += 1;
            return;
        }
        // authenticated from here on: refusals get an answer
        let mut rx = ReplayWindow::default();
        rx.commit(h.seq);
        let mut tmp = Session {
            room_id: hello.room_id.clone(),
            slot: hello.slot,
            addr: src,
            addr_rx_us: now,
            path: VPath::validated(),
            keys: k,
            rx,
            // SEC-3: the next seq base (see next_seq_base), so a session id the hub saw before never repeats a
            // (key, nonce) of the earlier session; REJECTs use the upper half
            tx_seq: 0,
            last_rx_us: now,
            pkts: (0.0, 0),
            bytes: (0.0, 0),
        };
        let refuse = |hub: &mut VoiceHub, tmp: &mut Session, code: u8| {
            tmp.tx_seq = 0x8000_0000 | ((hub.counters.rejects as u32).wrapping_add(1) & 0x7FFF_FFFF);
            let d = seal(kind::REJECT, h.session_id, tmp.tx_seq, &code_body(code), &tmp.keys.s2c);
            hub.counters.rejects += 1;
            hub.counters.tx_dgrams += 1;
            hub.counters.tx_bytes += d.len() as u64;
            hub.out.push(Out { dst: src, bytes: d });
        };
        if hello.proto != PROTO {
            refuse(self, &mut tmp, reject::PROTO);
            return;
        }
        let last = self.rooms.get(&hello.room_id).map(|r| r.last_client_ms[slot]).unwrap_or(0);
        if hello.client_time_ms < last {
            refuse(self, &mut tmp, reject::STALE);
            return;
        }
        // SEC1-12: a time far ahead of the server's clock would lock the seat's real
        // player out (it is refused as stale until the clocks meet); dedicated only
        if self.cfg.hello_future_ms > 0
            && hello.client_time_ms > crate::util::unix_ms().saturating_add(self.cfg.hello_future_ms)
        {
            refuse(self, &mut tmp, reject::STALE);
            return;
        }
        let old = self.rooms.get(&hello.room_id).and_then(|r| r.sessions[slot]);
        if old.is_none() && self.sessions.len() >= self.cfg.max_sessions {
            refuse(self, &mut tmp, reject::FULL);
            return;
        }
        if let Some(old_id) = old {
            self.counters.sessions_replaced += 1;
            self.drop_session(old_id, Some(bye::REPLACED));
        }
        if let Some(r) = self.rooms.get_mut(&hello.room_id) {
            r.sessions[slot] = Some(h.session_id);
            r.last_client_ms[slot] = hello.client_time_ms;
            r.talk_us[slot] = 0;
        }
        tmp.tx_seq = self.next_seq_base;
        self.next_seq_base = self.next_seq_base.wrapping_add(SEQ_BASE_STEP) & 0x3FFF_FFFF;
        self.sessions.insert(h.session_id, tmp);
        self.counters.sessions_created += 1;
        let w = self.welcome(&hello.room_id);
        self.send(h.session_id, kind::WELCOME, &w);
    }

    fn welcome(&self, room_id: &str) -> Vec<u8> {
        let members = self.rooms.get(room_id).map(Self::members_bitmap).unwrap_or(0);
        Welcome {
            proto: PROTO,
            frame_ms: FRAME_MS,
            max_speakers: self.cfg.max_speakers,
            member_kbps: self.cfg.member_kbps.min(u16::MAX as u32) as u16,
            members,
            room_kbps: self.cfg.room_kbps,
        }
        .encode()
    }

    fn on_frame(&mut self, now: u64, id: u64, d: &[u8]) {
        let b = body(d);
        let Some(f) = Frame::decode(b) else {
            self.counters.drop_bad += 1;
            return;
        };
        self.counters.frames_in += 1;
        let cfg = self.cfg.clone();
        let (room_id, slot) = {
            let s = self.sessions.get_mut(&id).expect("session");
            // per member: packets and bytes per second
            if !crate::util::bucket_take(&mut s.pkts, now, (cfg.member_pps / 2.0).max(5.0), cfg.member_pps)
                || !take_bytes(&mut s.bytes, now, cfg.member_kbps as f64 * 250.0, cfg.member_kbps as f64 * 125.0, d.len())
            {
                self.counters.drop_member_cap += 1;
                return;
            }
            (s.room_id.clone(), s.slot as usize)
        };
        let end = f.flags & frame_flag::END != 0;
        let talking_now = self.rooms.get(&room_id).map(|r| self.talking_bitmap(r, now)).unwrap_or(0);
        let Some(room) = self.rooms.get_mut(&room_id) else {
            self.counters.drop_unknown += 1;
            return;
        };
        if end {
            if room.talk_us[slot] == 0 {
                return; // nothing was forwarded from this spurt: no END either
            }
            room.talk_us[slot] = 0;
        } else {
            let me = 1u8 << slot;
            let others = (talking_now & !me).count_ones();
            if talking_now & me == 0 && others >= cfg.max_speakers as u32 {
                self.counters.drop_speaker_cap += 1;
                return;
            }
            room.talk_us[slot] = now;
        }
        let targets: Vec<u64> = room
            .sessions
            .iter()
            .enumerate()
            .filter(|(s, id_)| *s != slot && id_.is_some())
            .filter_map(|(_, id_)| *id_)
            .collect();
        let mut fwd = Vec::with_capacity(2 + b.len());
        fwd.push(slot as u8);
        fwd.push(0);
        fwd.extend_from_slice(b);
        let out_len = HDR_LEN + fwd.len() + TAG_LEN;
        for t in targets {
            let room = self.rooms.get_mut(&room_id).expect("room");
            if !take_bytes(&mut room.egress, now, cfg.room_kbps as f64 * 250.0, cfg.room_kbps as f64 * 125.0, out_len) {
                self.counters.drop_room_cap += 1;
                continue;
            }
            if !take_bytes(&mut self.global, now, cfg.global_kbps as f64 * 250.0, cfg.global_kbps as f64 * 125.0, out_len) {
                self.counters.drop_global_cap += 1;
                continue;
            }
            self.send(t, kind::FRAME_FWD, &fwd);
            self.counters.frames_fwd += 1;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::super::client::{ClientEvent, VoiceClient};
    use super::*;

    /// 3.6 G-ONE-CIKAN: the talk reports follow the forwarded audio (on with a frame, off with END, the hold or the room)
    #[test]
    fn take_talk_reports_changes_only() {
        let mut hub = VoiceHub::new(HubConfig::default());
        let mut cs = room(&mut hub, 3);
        join_all(&mut hub, &mut cs, 1_000);
        assert!(hub.take_talk(1_500).is_empty());
        let t = 2_000;
        hub.on_datagram(t, addr(1), &cs[1].frame(t, 1, frame_flag::START, 0, &[1, 2, 3]));
        assert_eq!(hub.take_talk(t), vec![("ODA-1".to_string(), 0b010)]);
        assert!(hub.take_talk(t + 1).is_empty());
        hub.on_datagram(t + 20_000, addr(2), &cs[2].frame(t + 20_000, 1, frame_flag::START, 0, &[1, 2, 3]));
        assert_eq!(hub.take_talk(t + 20_000), vec![("ODA-1".to_string(), 0b110)]);
        hub.on_datagram(t + 40_000, addr(1), &cs[1].frame(t + 40_000, 2, frame_flag::END, 0, &[]));
        assert_eq!(hub.take_talk(t + 40_000), vec![("ODA-1".to_string(), 0b100)]);
        // seat 2 stops without END: off once the hold is over
        let late = t + 20_000 + hub.cfg.speaker_hold_us + 1;
        assert_eq!(hub.take_talk(late), vec![("ODA-1".to_string(), 0)]);
        hub.on_datagram(late + 10, addr(0), &cs[0].frame(late + 10, 1, frame_flag::START, 0, &[9]));
        assert_eq!(hub.take_talk(late + 10), vec![("ODA-1".to_string(), 0b001)]);
        hub.on_cmd(late + 20, VoiceCmd::CloseRoom("ODA-1".into()));
        assert_eq!(hub.take_talk(late + 20), vec![("ODA-1".to_string(), 0)]);
        assert!(hub.take_talk(late + 30).is_empty());
    }

    fn addr(p: u16) -> SocketAddr {
        format!("10.0.0.{}:{}", p % 200 + 1, 40000 + p).parse().unwrap()
    }

    fn room(hub: &mut VoiceHub, n: u8) -> Vec<VoiceClient> {
        let members: Vec<(u8, String)> = (0..n).map(|s| (s, format!("tok{:02}", s))).collect();
        hub.on_cmd(0, VoiceCmd::Room { room_id: "ODA-1".into(), members: members.clone() });
        members
            .iter()
            .map(|(s, t)| VoiceClient::new(t, "ODA-1", *s, 1000 + *s as u64, 1))
            .collect()
    }

    /// Deliver the hub's output to the clients by address; returns events per client.
    fn deliver(hub: &mut VoiceHub, cs: &mut [VoiceClient]) -> Vec<Vec<ClientEvent>> {
        let mut ev: Vec<Vec<ClientEvent>> = vec![Vec::new(); cs.len()];
        for o in hub.take_out() {
            for (i, c) in cs.iter_mut().enumerate() {
                if o.dst == addr(i as u16) {
                    if let Some(e) = c.on_datagram(&o.bytes) {
                        ev[i].push(e);
                    }
                }
            }
        }
        ev
    }

    fn join_all(hub: &mut VoiceHub, cs: &mut [VoiceClient], now: u64) {
        for (i, c) in cs.iter_mut().enumerate() {
            let h = c.hello(now);
            hub.on_datagram(now, addr(i as u16), &h);
        }
        let ev = deliver(hub, cs);
        for e in &ev {
            assert!(e.iter().any(|x| matches!(x, ClientEvent::Welcome(_))), "{:?}", e);
        }
    }

    #[test]
    fn frames_reach_every_other_member_only() {
        let mut hub = VoiceHub::new(HubConfig::default());
        let mut cs = room(&mut hub, 4);
        join_all(&mut hub, &mut cs, 1_000);
        let d = cs[1].frame(2_000, 1, frame_flag::START, 100, &[1, 2, 3]);
        hub.on_datagram(2_000, addr(1), &d);
        let ev = deliver(&mut hub, &mut cs);
        for (i, e) in ev.iter().enumerate() {
            let got: Vec<_> = e.iter().filter(|x| matches!(x, ClientEvent::Frame { from: 1, .. })).collect();
            assert_eq!(got.len(), if i == 1 { 0 } else { 1 }, "client {}", i);
        }
        assert_eq!(hub.counters.frames_fwd, 3);
    }

    #[test]
    fn unknown_and_forged_cost_nothing() {
        let mut hub = VoiceHub::new(HubConfig::default());
        let mut cs = room(&mut hub, 2);
        // a seat with a wrong token: HELLO tag fails
        let mut evil = VoiceClient::new("not-the-token", "ODA-1", 0, 77, 1);
        hub.on_datagram(1, addr(9), &evil.hello(1));
        assert_eq!(hub.counters.drop_bad_tag, 1);
        assert!(hub.take_out().is_empty(), "no answer to unauthenticated traffic");
        // a room that does not exist
        let mut nobody = VoiceClient::new("x", "ODA-404", 0, 78, 1);
        hub.on_datagram(1, addr(9), &nobody.hello(1));
        assert_eq!(hub.counters.drop_unknown, 1);
        // a frame of a session that never said HELLO
        hub.on_datagram(1, addr(0), &cs[0].frame(1, 1, frame_flag::START, 1, &[1]));
        assert_eq!(hub.counters.drop_unknown, 2);
        assert_eq!(hub.session_count(), 0);
        join_all(&mut hub, &mut cs, 10);
        // a replayed frame
        let d = cs[0].frame(20, 1, frame_flag::START, 1, &[1]);
        hub.on_datagram(20, addr(0), &d);
        hub.on_datagram(21, addr(0), &d);
        assert_eq!(hub.counters.drop_replayed, 1);
    }

    #[test]
    fn member_cap_and_speaker_cap() {
        let cfg = HubConfig { max_speakers: 2, ..HubConfig::default() };
        let mut hub = VoiceHub::new(cfg);
        let mut cs = room(&mut hub, 4);
        join_all(&mut hub, &mut cs, 1);
        // a flood from member 0: 200 frames at once -> the packet bucket stops it
        for i in 0..200u32 {
            let d = cs[0].frame(100, i + 1, if i == 0 { frame_flag::START } else { 0 }, 1, &[0u8; 60]);
            hub.on_datagram(100, addr(0), &d);
        }
        assert!(hub.counters.drop_member_cap >= 150, "{:?}", hub.counters);
        let _ = hub.take_out();
        // members 0 and 1 talk; member 2 is the third speaker -> dropped
        let t = 2_000_000;
        hub.on_datagram(t, addr(1), &cs[1].frame(t, 1, frame_flag::START, 1, &[1]));
        hub.on_datagram(t, addr(0), &cs[0].frame(t, 300, 0, 1, &[1]));
        let before = hub.counters.drop_speaker_cap;
        hub.on_datagram(t, addr(2), &cs[2].frame(t, 1, frame_flag::START, 1, &[1]));
        assert_eq!(hub.counters.drop_speaker_cap, before + 1);
        // member 1 ends its spurt -> member 2 may talk
        hub.on_datagram(t + 1, addr(1), &cs[1].frame(t + 1, 2, frame_flag::END, 0, &[]));
        hub.on_datagram(t + 2, addr(2), &cs[2].frame(t + 2, 2, frame_flag::START, 1, &[1]));
        assert_eq!(hub.counters.drop_speaker_cap, before + 1);
        // and once the hold time passed without frames, a silent speaker frees its place too
        let later = t + 2 + 500_000;
        hub.on_datagram(later, addr(3), &cs[3].frame(later, 1, frame_flag::START, 1, &[1]));
        assert_eq!(hub.counters.drop_speaker_cap, before + 1);
    }

    /// v3.1 VOICE8: 7 talkers in a room of 8 for 20 s (virtual time, 20 ms frames of 90 bytes: Opus at 24 kbps is
    /// 60 on average, a loud spurt goes above it). With the talker cap at 7 and the room cap that goes with it,
    /// every frame reaches every other member; with 7 talkers under the 4-talker room cap (2048) the egress cap
    /// cuts them; with the default 4 talkers the 5th..7th are refused by the speaker cap.
    #[test]
    fn seven_talkers_with_the_scaled_room_cap() {
        assert_eq!(room_kbps_for_speakers(1), 2048);
        assert_eq!(room_kbps_for_speakers(4), 2048);
        assert_eq!(room_kbps_for_speakers(5), 2560);
        assert_eq!(room_kbps_for_speakers(7), 3584);
        assert_eq!(room_kbps_for_speakers(8), 4096);
        let run = |speakers: u8, room_kbps: u32| -> (u64, VoiceCounters, Vec<[u32; 8]>) {
            let cfg = HubConfig { max_speakers: speakers, room_kbps, ..HubConfig::default() };
            let mut hub = VoiceHub::new(cfg);
            let mut cs = room(&mut hub, 8);
            join_all(&mut hub, &mut cs, 1);
            let mut heard = vec![[0u32; 8]; 8];
            let mut fwd = 0u64;
            for k in 0..1000u32 {
                let t = 1_000_000 + k as u64 * 20_000;
                for s in 1..8usize {
                    let flags = if k == 0 { frame_flag::START } else { 0 };
                    let d = cs[s].frame(t, k + 1, flags, 200, &[s as u8; 90]);
                    hub.on_datagram(t, addr(s as u16), &d);
                }
                for (i, ev) in deliver(&mut hub, &mut cs).into_iter().enumerate() {
                    for e in ev {
                        if let ClientEvent::Frame { from, .. } = e {
                            heard[i][from as usize] += 1;
                            fwd += 1;
                        }
                    }
                }
            }
            (fwd, hub.counters.clone(), heard)
        };
        // 7 talkers, the scaled room cap: 7 copies of every frame (member 0 hears 7, each talker the other 6)
        let (fwd, c, heard) = run(7, room_kbps_for_speakers(7));
        assert_eq!(fwd, 1000 * 7 * 7, "{:?}", c);
        assert_eq!((c.drop_room_cap, c.drop_speaker_cap, c.drop_member_cap), (0, 0, 0));
        assert!((1..8).all(|s| heard[0][s] == 1000), "member 0 hears all 7: {:?}", heard[0]);
        assert!(heard.iter().enumerate().all(|(i, h)| h[i] == 0), "nobody hears himself");
        // 7 talkers under the 4-talker room cap (2048 = 256 kB/s; 7 x 7 x 50 x 128 B = 314 kB/s): cut once its 2 s
        // burst is spent
        let (fwd, c, _) = run(7, 2048);
        assert!(c.drop_room_cap > 0 && fwd < 1000 * 7 * 7, "{:?}", c);
        // the default 4 talkers: the first 4 keep their places, the 5th..7th are refused
        let (_, c, heard) = run(4, room_kbps_for_speakers(4));
        assert_eq!(c.drop_speaker_cap, 1000 * 3, "{:?}", c);
        assert_eq!((1..8).filter(|s| heard[0][*s] > 0).count(), 4, "member 0 hears 4: {:?}", heard[0]);
    }

    #[test]
    fn room_egress_cap() {
        let cfg = HubConfig { room_kbps: 8, member_kbps: 10_000, member_pps: 10_000.0, ..HubConfig::default() };
        let mut hub = VoiceHub::new(cfg);
        let mut cs = room(&mut hub, 8);
        join_all(&mut hub, &mut cs, 1);
        for i in 0..50u32 {
            let d = cs[0].frame(10, i + 1, if i == 0 { frame_flag::START } else { 0 }, 1, &[0u8; 100]);
            hub.on_datagram(10, addr(0), &d);
        }
        assert!(hub.counters.drop_room_cap > 0);
        // 8 kbps = 1000 B/s, burst 2000 B: at most ~14 copies of ~140 B
        assert!(hub.counters.frames_fwd <= 15, "{}", hub.counters.frames_fwd);
    }

    #[test]
    fn hello_limit_follows_the_config_and_keys_ipv6_by_its_slash_64() {
        // v3 abuse limits: burst 3, no refill; the HELLO budget is per source key
        let cfg = HubConfig { hello_burst: 3.0, hello_per_s: 0.0, ..HubConfig::default() };
        let mut hub = VoiceHub::new(cfg);
        let mut cs = room(&mut hub, 2);
        // three forged HELLOs from three addresses of one /64 use up its burst (tag checks happen, so they count)
        for i in 1..=3u16 {
            let src: SocketAddr = format!("[2001:db8:1:2::{:x}]:40000", i).parse().unwrap();
            let mut evil = VoiceClient::new("not-the-token", "ODA-1", 0, 900 + i as u64, 1);
            hub.on_datagram(10, src, &evil.hello(10));
        }
        assert_eq!(hub.counters.drop_bad_tag, 3);
        assert_eq!(hub.counters.drop_hello_rate, 0);
        // a real seat behind a fourth address of the same /64 is limited now (no key derivation spent)
        let same64: SocketAddr = "[2001:db8:1:2:aaaa::1]:40001".parse().unwrap();
        hub.on_datagram(11, same64, &cs[0].hello(11));
        assert_eq!(hub.counters.drop_hello_rate, 1);
        assert_eq!(hub.session_count(), 0);
        // another /64 and an IPv4 source still have their budget
        let other64: SocketAddr = "[2001:db8:1:3::1]:40002".parse().unwrap();
        hub.on_datagram(12, other64, &cs[0].hello(12));
        hub.on_datagram(12, addr(1), &cs[1].hello(12));
        assert_eq!(hub.session_count(), 2);
        assert_eq!(hub.counters.drop_hello_rate, 1);
    }

    #[test]
    fn directory_removal_ends_the_session_and_stale_hello_refused() {
        let mut hub = VoiceHub::new(HubConfig::default());
        let mut cs = room(&mut hub, 2);
        join_all(&mut hub, &mut cs, 1);
        assert_eq!(hub.session_count(), 2);
        // slot 1 left the room
        hub.on_cmd(5, VoiceCmd::Room { room_id: "ODA-1".into(), members: vec![(0, "tok00".into())] });
        assert_eq!(hub.session_count(), 1);
        let ev = deliver(&mut hub, &mut cs);
        assert!(ev[1].iter().any(|e| matches!(e, ClientEvent::Bye(bye::REMOVED))));
        // a new session of slot 0 with an older client time is refused
        let mut old = VoiceClient::new("tok00", "ODA-1", 0, 555, 0);
        hub.on_datagram(6, addr(5), &old.hello(6));
        let out = hub.take_out();
        assert_eq!(out.len(), 1);
        assert_eq!(old.on_datagram(&out[0].bytes), Some(ClientEvent::Reject(reject::STALE)));
        // a newer one replaces the old session (BYE REPLACED to the old address)
        let mut newer = VoiceClient::new("tok00", "ODA-1", 0, 556, crate::util::unix_ms());
        hub.on_datagram(7, addr(6), &newer.hello(7));
        assert_eq!(hub.counters.sessions_replaced, 1);
        assert_eq!(hub.session_count(), 1);
        // timeouts
        hub.poll(7 + 16_000_000);
        assert_eq!(hub.session_count(), 0);
        hub.on_cmd(8, VoiceCmd::CloseRoom("ODA-1".into()));
        assert_eq!(hub.snapshot().rooms, 0);
    }

    /// SEC1-12: on the dedicated server a HELLO more than 15 minutes ahead of the
    /// clock is refused (STALE) and never stored, so it cannot lock the seat's
    /// real player out; 14 minutes ahead is accepted.
    #[test]
    fn sec1_12_far_future_hello_time_is_refused() {
        let mut hub = VoiceHub::new(HubConfig { hello_future_ms: crate::relay::HELLO_FUTURE_MS, ..HubConfig::default() });
        hub.on_cmd(0, VoiceCmd::Room { room_id: "ODA-1".into(), members: vec![(0, "tok00".into())] });
        let now_ms = crate::util::unix_ms();
        let mut evil = VoiceClient::new("tok00", "ODA-1", 0, 90, now_ms + 16 * 60 * 1000);
        hub.on_datagram(1, addr(3), &evil.hello(1));
        let out = hub.take_out();
        assert_eq!(out.len(), 1);
        assert_eq!(evil.on_datagram(&out[0].bytes), Some(ClientEvent::Reject(reject::STALE)));
        assert_eq!(hub.session_count(), 0);
        // the real holder (its clock 14 minutes ahead is fine) joins right after
        let mut real = VoiceClient::new("tok00", "ODA-1", 0, 91, now_ms + 14 * 60 * 1000);
        hub.on_datagram(2, addr(0), &real.hello(2));
        assert_eq!(hub.session_count(), 1);
    }

    /// SEC5-REV-1: in LAN mode (default config, `hello_future_ms` 0) the server is a
    /// player's own device and its clock may be an hour off either way: a client
    /// whose time is an hour ahead of, or an hour behind, the host clock is accepted
    /// (the host's clock is the wrong one; the stale rule only compares client times).
    #[test]
    fn sec5_rev1_lan_hub_accepts_any_client_time() {
        let now_ms = crate::util::unix_ms();
        for (k, t) in [now_ms + 3_600_000, now_ms.saturating_sub(3_600_000), now_ms + 86_400_000].into_iter().enumerate() {
            let mut hub = VoiceHub::new(HubConfig::default());
            hub.on_cmd(0, VoiceCmd::Room { room_id: "ODA-1".into(), members: vec![(0, "tok00".into())] });
            let mut c = VoiceClient::new("tok00", "ODA-1", 0, 90 + k as u64, t);
            hub.on_datagram(1, addr(0), &c.hello(1));
            assert_eq!(hub.session_count(), 1, "client time {}", t);
        }
    }

    /// SEC1-14: another IP does not take a live session over; the old address
    /// keeps it. After the old address is silent for 4 s the session moves, and
    /// forwarded audio to the new address is held to 3x what it sent until the
    /// path has sent 8 datagrams over 5 s. A port change of the same IP (a NAT
    /// mapping that moved) is adopted at once, as before.
    #[test]
    fn sec1_14_other_ip_needs_silence_and_a_budget() {
        let mut hub = VoiceHub::new(HubConfig::default());
        let mut cs = room(&mut hub, 3);
        join_all(&mut hub, &mut cs, 1_000);
        let evil: SocketAddr = "198.51.100.77:5000".parse().unwrap();
        // a spoofed source while client 1 is alive: not adopted, nothing forwarded there
        let ping = cs[1].ping(7, false);
        hub.on_datagram(2_000, evil, &ping);
        assert_eq!(hub.counters.drop_path, 1);
        hub.on_datagram(3_000, addr(0), &cs[0].frame(3_000, 1, frame_flag::START, 100, &[1, 2, 3]));
        assert!(hub.take_out().iter().all(|o| o.dst != evil));
        // a port change of the same IP is a NAT rebind: adopted
        let rebind: SocketAddr = format!("10.0.0.{}:{}", 2, 51000).parse().unwrap();
        hub.on_datagram(4_000, rebind, &cs[1].ping(8, false));
        assert_eq!(hub.counters.drop_path, 1);
        let out = hub.take_out();
        assert!(out.iter().any(|o| o.dst == rebind), "the PONG follows the new port");
        // client 1 moves to another IP and its old address goes quiet: adopted after 4 s of silence
        let moved: SocketAddr = "203.0.113.5:6000".parse().unwrap();
        let t = 4_000 + PATH_SILENCE_US + 1;
        hub.on_datagram(t, moved, &cs[1].ping(9, false));
        assert_eq!(hub.counters.drop_path, 1);
        assert!(hub.take_out().iter().any(|o| o.dst == moved), "PONG to the new address");
        // its listener budget: 3 x (the one PING it sent from there) = 3 x 40 bytes (B2V/2): a 100-byte frame does not fit
        let t = t + 1_000;
        hub.on_datagram(t, addr(0), &cs[0].frame(t, 2, 0, 100, &[7u8; 100]));
        let out = hub.take_out();
        assert!(out.iter().all(|o| o.dst != moved), "audio held back on the unvalidated path");
        assert!(hub.counters.drop_path >= 2);
        // 8 datagrams over 5 s validate the path: audio flows again
        let mut tt = t;
        for i in 0..8u32 {
            tt += 800_000;
            hub.on_datagram(tt, moved, &cs[1].ping(20 + i, false));
        }
        let _ = hub.take_out();
        tt += 1_000;
        hub.on_datagram(tt, addr(0), &cs[0].frame(tt, 3, 0, 100, &[1, 2, 3]));
        assert!(hub.take_out().iter().any(|o| o.dst == moved), "validated: audio reaches the new address");
    }

    /// [3.6 H-095] one default for every host type: the server's hub config has 7 talkers and the room cap of 7, the
    /// C++ twin (`kDefaultVoiceTalkers`, app20/lansrv/src/voice_talkers.h) says the same number, and the hub's low-level
    /// default stays 4 (the drift vectors record it).
    #[test]
    fn server_default_is_seven_talkers_in_both_languages() {
        let c = HubConfig::server_default();
        assert_eq!(DEFAULT_VOICE_TALKERS, 7);
        assert_eq!(c.max_speakers, 7);
        assert_eq!(c.room_kbps, 3584);
        assert_eq!(c.room_kbps, room_kbps_for_speakers(7));
        assert_eq!(HubConfig::default().max_speakers, 4, "the drift vectors' cfg lines");
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../app20/lansrv/src/voice_talkers.h");
        if let Ok(h) = std::fs::read_to_string(&path) {   // absent only in a crate-only checkout
            let n: u8 = h
                .lines()
                .find(|l| l.contains("kDefaultVoiceTalkers") && l.contains('='))
                .and_then(|l| l.split('=').nth(1))
                .and_then(|r| r.trim().trim_end_matches(';').trim().parse().ok())
                .expect("kDefaultVoiceTalkers = N; in voice_talkers.h");
            assert_eq!(n, DEFAULT_VOICE_TALKERS, "the Rust and C++ defaults must be the same number");
        }
    }
}
