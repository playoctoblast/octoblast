//! Voice-hub drift vectors (V3-VOICE in the C++ LAN server, ruling 71; docs/V3_LANSRV.md §17): transcripts of the
//! Rust `VoiceHub` (net/blt2-net src/voice/hub.rs, public API only) driven by the crate's reference `VoiceClient`s
//! and by hand-made datagrams (forged, replayed, oversized, malformed). Every datagram and directory command into
//! the hub is written in full, every datagram out in full and in order, and the counters after every operation;
//! the C++ hub (app20/lansrv/src/voice_hub.cpp) replays the inputs and must give the same outputs byte for byte
//! (ctest lansrv_voice).
//!
//! The hub's only per-instance randomness is the HELLO table's slot hash (std RandomState): every scenario is
//! generated on three hub instances whose transcripts must be identical (else two sources shared a slot and the
//! scenario is refused here). The C++ side uses a fixed key for that table.
//!
//! Format (one scenario per file `voice_<name>.txt`):
//!   scenario <name>
//!   cfg member_kbps=.. member_pps=.. max_speakers=.. room_kbps=.. global_kbps=.. max_sessions=..
//!       session_timeout_us=.. speaker_hold_us=.. hello_burst=.. hello_per_s=..      (one line; f64 as Rust's {:?})
//!   D <now> room <room_id> <slot>:<token hex>,...|-        on_cmd(Room)
//!   D <now> close <room_id>                                on_cmd(CloseRoom)
//!   I <now> <ip:port> <datagram hex>|-                     on_datagram
//!   P <now>                                                poll
//!   o <ip:port> <hex>                                      take_out after the operation above, in order
//!   K <counter>=<n> ... sessions=<n> rooms=<n>             after every operation: the non-zero counters (serde
//!                                                          names, struct order), the session and room counts
//!   end
//! `#` lines say what a step is for.
//!
//! voice_dir.txt: the lobby's side (lobby.rs voice_sync): lobby transcripts as lobby.txt (lobby_vec.rs) with the
//! voice directory commands each request caused, `voice room <id> <slot>:$T<k>,...|-` / `voice close <id>`,
//! sorted within one request.

use std::fmt::Write as _;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::voice::client::{ClientEvent, VoiceClient};
use blt2_net::voice::hub::{HubConfig, Out as HubOut, VoiceCmd, VoiceHub};
use blt2_net::voice::{self as v, bye, frame_flag, kind, reject};

use crate::{hexs, Out};

fn addr(i: u8) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 0, 0, i + 1)), 40000 + i as u16)
}

/// A lobby-like token (32 hex characters) for a seat; `gen` > 0 for a later occupant of the same seat.
fn tok(slot: u8, gen: u8) -> String {
    format!("{:02x}{:02x}{}", slot, gen, "5eed".repeat(7))
}

fn cfg_line(c: &HubConfig) -> String {
    // hello_future_ms is written only when set (0 = LAN default), so the other transcripts keep their cfg line
    let fut = if c.hello_future_ms != 0 { format!(" hello_future_ms={}", c.hello_future_ms) } else { String::new() };
    format!(
        "cfg member_kbps={} member_pps={:?} max_speakers={} room_kbps={} global_kbps={} max_sessions={} \
         session_timeout_us={} speaker_hold_us={} hello_burst={:?} hello_per_s={:?}",
        c.member_kbps,
        c.member_pps,
        c.max_speakers,
        c.room_kbps,
        c.global_kbps,
        c.max_sessions,
        c.session_timeout_us,
        c.speaker_hold_us,
        c.hello_burst,
        c.hello_per_s
    ) + &fut
}

fn k_line(h: &VoiceHub) -> String {
    let c = &h.counters;
    let f: [(&str, u64); 22] = [
        ("rx_dgrams", c.rx_dgrams),
        ("rx_bytes", c.rx_bytes),
        ("tx_dgrams", c.tx_dgrams),
        ("tx_bytes", c.tx_bytes),
        ("frames_in", c.frames_in),
        ("frames_fwd", c.frames_fwd),
        ("drop_bad", c.drop_bad),
        ("drop_unknown", c.drop_unknown),
        ("drop_bad_tag", c.drop_bad_tag),
        ("drop_replayed", c.drop_replayed),
        ("drop_hello_rate", c.drop_hello_rate),
        ("drop_path", c.drop_path),
        ("drop_member_cap", c.drop_member_cap),
        ("drop_speaker_cap", c.drop_speaker_cap),
        ("drop_room_cap", c.drop_room_cap),
        ("drop_global_cap", c.drop_global_cap),
        ("drop_queue_full", c.drop_queue_full),
        ("sessions_created", c.sessions_created),
        ("sessions_replaced", c.sessions_replaced),
        ("sessions_timed_out", c.sessions_timed_out),
        ("sessions_removed", c.sessions_removed),
        ("rejects", c.rejects),
    ];
    let mut s = String::from("K");
    for (n, x) in f {
        if x != 0 {
            let _ = write!(s, " {}={}", n, x);
        }
    }
    let snap = h.snapshot();
    let _ = write!(s, " sessions={} rooms={}", snap.sessions, snap.rooms);
    s
}

/// One hub under test and its transcript.
struct H {
    hub: VoiceHub,
    t: String,
}

impl H {
    fn new(name: &str, cfg: HubConfig) -> H {
        let mut h = H { hub: VoiceHub::new(cfg.clone()), t: String::new() };
        h.line(&format!("scenario {}", name));
        h.line(&cfg_line(&cfg));
        h
    }
    fn line(&mut self, s: &str) {
        self.t.push_str(s);
        self.t.push('\n');
    }
    fn note(&mut self, s: &str) {
        self.line(&format!("# {}", s));
    }
    fn after(&mut self) -> Vec<HubOut> {
        let out = self.hub.take_out();
        for o in &out {
            let l = format!("o {} {}", o.dst, hexs(&o.bytes));
            self.line(&l);
        }
        let k = k_line(&self.hub);
        self.line(&k);
        out
    }
    fn room(&mut self, now: u64, id: &str, members: &[(u8, String)]) -> Vec<HubOut> {
        let m: Vec<String> = members.iter().map(|(s, t)| format!("{}:{}", s, hexs(t.as_bytes()))).collect();
        self.line(&format!("D {} room {} {}", now, id, if m.is_empty() { "-".into() } else { m.join(",") }));
        self.hub.on_cmd(now, VoiceCmd::Room { room_id: id.to_string(), members: members.to_vec() });
        self.after()
    }
    fn close(&mut self, now: u64, id: &str) -> Vec<HubOut> {
        self.line(&format!("D {} close {}", now, id));
        self.hub.on_cmd(now, VoiceCmd::CloseRoom(id.to_string()));
        self.after()
    }
    fn dg(&mut self, now: u64, src: SocketAddr, d: &[u8]) -> Vec<HubOut> {
        self.line(&format!("I {} {} {}", now, src, if d.is_empty() { "-".into() } else { hexs(d) }));
        self.hub.on_datagram(now, src, d);
        self.after()
    }
    fn poll(&mut self, now: u64) -> Vec<HubOut> {
        self.line(&format!("P {}", now));
        self.hub.poll(now);
        self.after()
    }
}

/// The events a client gets from the hub's outputs addressed to `a`.
fn events(c: &mut VoiceClient, outs: &[HubOut], a: SocketAddr) -> Vec<ClientEvent> {
    outs.iter().filter(|o| o.dst == a).filter_map(|o| c.on_datagram(&o.bytes)).collect()
}

fn frames_from(ev: &[ClientEvent], slot: u8) -> usize {
    ev.iter().filter(|e| matches!(e, ClientEvent::Frame { from, .. } if *from == slot)).count()
}

fn welcomed(ev: &[ClientEvent]) -> bool {
    ev.iter().any(|e| matches!(e, ClientEvent::Welcome(_)))
}

fn members(n: u8, gen: u8) -> Vec<(u8, String)> {
    (0..n).map(|s| (s, tok(s, gen))).collect()
}

/// A sealed datagram with any header and body (the client-side key of a seat).
fn sealed(k: u8, sid: u64, seq: u32, body: &[u8], token: &str, room: &str, slot: u8) -> Vec<u8> {
    v::seal(k, sid, seq, body, &v::keys(token, room, slot, sid).c2s)
}

fn frame_body(seq: u32, flags: u8, level: u8, t: u32, opus: &[u8]) -> Vec<u8> {
    v::Frame { frame_seq: seq, flags, level, t_send_us: t, opus: opus.to_vec() }.encode()
}

/// A raw HELLO body with every field given (malformed ones included).
fn hello_body(room: &[u8], room_len: u8, slot: u8, flags: u8, time: u64, proto: u16, rsv: u16) -> Vec<u8> {
    let mut b = vec![room_len];
    b.extend_from_slice(room);
    b.push(slot);
    b.push(flags);
    b.extend_from_slice(&time.to_le_bytes());
    b.extend_from_slice(&proto.to_le_bytes());
    b.extend_from_slice(&rsv.to_le_bytes());
    b
}

const T0: u64 = 1_761_000_000_000;

// ------------------------------------------------------------------ scenarios

fn normal(h: &mut H) {
    let room = "ODA-001";
    h.note("two members: HELLO -> WELCOME (members bitmap grows), frames both ways, END, PING/PONG");
    h.room(1_000, room, &members(2, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0x1111_0000_0000_0001, T0);
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0x2222_0000_0000_0002, T0 + 100);
    let o = h.dg(2_000, addr(0), &a.hello(2_000));
    assert!(welcomed(&events(&mut a, &o, addr(0))));
    let o = h.dg(2_100, addr(1), &b.hello(2_100));
    assert!(welcomed(&events(&mut b, &o, addr(1))));
    let mut heard = 0;
    for i in 1..=10u32 {
        let t = 3_000 + 20_000 * i as u64;
        let d = a.frame(t, i, if i == 1 { frame_flag::START } else { 0 }, 50, &[i as u8; 40]);
        let o = h.dg(t, addr(0), &d);
        heard += frames_from(&events(&mut b, &o, addr(1)), 0);
    }
    assert_eq!(heard, 10, "B hears A");
    h.note("A releases push-to-talk: END is forwarded once; a second END has no spurt and is not");
    let o = h.dg(300_000, addr(0), &a.frame(300_000, 11, frame_flag::END, 0, &[]));
    assert_eq!(frames_from(&events(&mut b, &o, addr(1)), 0), 1);
    let o = h.dg(300_500, addr(0), &a.frame(300_500, 12, frame_flag::END, 0, &[]));
    assert!(o.is_empty());
    h.note("B talks back");
    for i in 1..=5u32 {
        let t = 400_000 + 20_000 * i as u64;
        let o = h.dg(t, addr(1), &b.frame(t, i, if i == 1 { frame_flag::START } else { 0 }, 70, &[0xA0 | i as u8; 30]));
        assert_eq!(frames_from(&events(&mut a, &o, addr(0)), 1), 1);
    }
    h.note("PING while B talks: PONG members 0b11 talking 0b10; after the 400 ms hold: talking 0");
    let o = h.dg(510_000, addr(0), &a.ping(9, false));
    assert!(events(&mut a, &o, addr(0)).contains(&ClientEvent::Pong { nonce: 9, members: 0b11, talking: 0b10 }));
    h.note("exactly at the end of the hold (400 ms after B's last frame) B no longer counts as talking");
    let o = h.dg(900_000, addr(0), &a.ping(11, false));
    assert!(events(&mut a, &o, addr(0)).contains(&ClientEvent::Pong { nonce: 11, members: 0b11, talking: 0 }));
    let o = h.dg(1_000_000, addr(0), &a.ping(10, true));
    assert!(events(&mut a, &o, addr(0)).contains(&ClientEvent::Pong { nonce: 10, members: 0b11, talking: 0 }));
    h.note("A re-sends HELLO (its WELCOME was lost): WELCOME again, same session");
    let o = h.dg(1_100_000, addr(0), &a.hello(1_100_000));
    assert!(welcomed(&events(&mut a, &o, addr(0))));
    h.note("B's NAT mapping moves: its next authenticated datagram comes from another port; replies follow it");
    let nb = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 0, 0, 2)), 41999);
    let o = h.dg(1_200_000, nb, &b.frame(1_200_000, 6, frame_flag::START, 70, &[7; 20]));
    assert_eq!(frames_from(&events(&mut a, &o, addr(0)), 1), 1);
    let o = h.dg(1_220_000, addr(0), &a.frame(1_220_000, 13, frame_flag::START, 60, &[8; 20]));
    assert_eq!(frames_from(&events(&mut b, &o, nb), 0), 1, "to B's new address");
    let o = h.dg(1_240_000, nb, &b.ping(3, true));
    assert!(o.iter().all(|x| x.dst == nb));
    h.note("A says BYE: its session ends; B's frames reach nobody; B's PONG shows members 0b10");
    h.dg(1_300_000, addr(0), &a.bye());
    let o = h.dg(1_320_000, nb, &b.frame(1_320_000, 7, 0, 70, &[9; 20]));
    assert!(o.is_empty());
    h.dg(1_340_000, nb, &b.ping(4, false));

    h.note("a second room of four (V3_VOICE four_members_and_leave): member 2's frames reach the 3 others only");
    let r2 = "ODA-002";
    h.room(2_000_000, r2, &members(4, 1));
    let mut cs: Vec<VoiceClient> = (0..4u8).map(|s| VoiceClient::new(&tok(s, 1), r2, s, 0x3333_0000_0000_0010 + s as u64, T0)).collect();
    let src = |s: u8| SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 0, 1, s + 1)), 42000 + s as u16);
    for s in 0..4u8 {
        let d = cs[s as usize].hello(2_100_000);
        let o = h.dg(2_100_000 + s as u64, src(s), &d);
        assert!(welcomed(&events(&mut cs[s as usize], &o, src(s))));
    }
    let mut got = [0usize; 4];
    for i in 1..=20u32 {
        let t = 2_200_000 + 20_000 * i as u64;
        let d = cs[2].frame(t, i, if i == 1 { frame_flag::START } else { 0 }, 99, &[7; 50]);
        let o = h.dg(t, src(2), &d);
        for s in 0..4u8 {
            got[s as usize] += frames_from(&events(&mut cs[s as usize], &o, src(s)), 2);
        }
    }
    assert_eq!(got, [20, 20, 0, 20]);
    let p = cs[3].ping(77, false);
    h.dg(2_700_000, src(3), &p);
}

fn forged(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(3, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA0, T0);
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0xB0, T0);
    h.note("unauthenticated traffic gets no answer: a HELLO with a wrong token, a HELLO with a flipped tag byte");
    let mut evil = VoiceClient::new("not-the-token", room, 0, 0xE0, T0);
    assert!(h.dg(2_000, addr(9), &evil.hello(2_000)).is_empty());
    let mut hd = a.hello(2_100);
    let n = hd.len();
    hd[n - 1] ^= 0x01;
    assert!(h.dg(2_100, addr(0), &hd).is_empty());
    h.dg(2_200, addr(0), &a.hello(2_200));
    h.dg(2_300, addr(1), &b.hello(2_300));
    h.note("frames under the wrong key: the s2c key, another seat's key, a header edited after sealing, a body edited");
    let ka = v::keys(&tok(0, 0), room, 0, 0xA0);
    let fb = frame_body(1, frame_flag::START, 1, 5, &[1, 2, 3]);
    assert!(h.dg(3_000, addr(0), &v::seal(kind::FRAME, 0xA0, 50, &fb, &ka.s2c)).is_empty());
    assert!(h.dg(3_010, addr(0), &sealed(kind::FRAME, 0xA0, 51, &fb, &tok(1, 0), room, 1)).is_empty());
    let mut e = sealed(kind::FRAME, 0xA0, 52, &fb, &tok(0, 0), room, 0);
    e[12] ^= 0x40; // seq 52 -> 116: not the sealed header
    assert!(h.dg(3_020, addr(0), &e).is_empty());
    let mut e = sealed(kind::FRAME, 0xA0, 53, &fb, &tok(0, 0), room, 0);
    e[4] = 0xB0; // B's session id: B's key does not verify it
    assert!(h.dg(3_030, addr(0), &e).is_empty());
    let mut e = sealed(kind::FRAME, 0xA0, 54, &fb, &tok(0, 0), room, 0);
    e[30] ^= 0xFF; // an opus byte
    assert!(h.dg(3_040, addr(0), &e).is_empty());
    h.note("authenticated, but server-to-client kinds from a client: dropped (bad)");
    for (i, k) in [kind::WELCOME, kind::REJECT, kind::FRAME_FWD, kind::PONG].iter().enumerate() {
        let d = sealed(*k, 0xA0, 60 + i as u32, &v::code_body(0), &tok(0, 0), room, 0);
        assert!(h.dg(4_000 + i as u64, addr(0), &d).is_empty());
    }
    h.note("authenticated FRAMEs with bodies the decoder refuses: unknown flag, END with audio, no audio, length off, short");
    let bad_frames: Vec<Vec<u8>> = vec![
        frame_body(1, 0x80, 1, 0, &[1]),
        frame_body(1, frame_flag::END, 0, 0, &[1]),
        frame_body(1, 0, 0, 0, &[]),
        {
            let mut b = frame_body(1, 0, 0, 0, &[1, 2, 3, 4, 5]);
            b[6] = 3;
            b
        },
        vec![1, 0, 0, 0, 0, 0],
    ];
    for (i, fbad) in bad_frames.iter().enumerate() {
        let d = sealed(kind::FRAME, 0xA0, 70 + i as u32, fbad, &tok(0, 0), room, 0);
        assert!(h.dg(5_000 + i as u64, addr(0), &d).is_empty());
    }
    h.note("authenticated PINGs with bodies the decoder refuses: flags 2, 7 bytes, a reserved byte set");
    let mut pb = v::ping_body(1, false);
    pb[4] = 2;
    h.dg(6_000, addr(0), &sealed(kind::PING, 0xA0, 80, &pb, &tok(0, 0), room, 0));
    h.dg(6_001, addr(0), &sealed(kind::PING, 0xA0, 81, &v::ping_body(1, false)[..7], &tok(0, 0), room, 0));
    let mut pb = v::ping_body(1, true);
    pb[7] = 1;
    h.dg(6_002, addr(0), &sealed(kind::PING, 0xA0, 82, &pb, &tok(0, 0), room, 0));
    h.note("B's BYE with any body ends its session (BYE bodies are not decoded)");
    h.dg(6_100, addr(1), &sealed(kind::BYE, 0xB0, 90, &[9, 9, 9, 9, 9], &tok(1, 0), room, 1));
    h.note("an authenticated HELLO of protocol 1 (B2V/1, 3.1): REJECT PROTO (seq 2^31 + n, the new session's own key)");
    let hb = hello_body(room.as_bytes(), 7, 2, 0, T0, 1, 0);
    let o = h.dg(7_000, addr(2), &sealed(kind::HELLO, 0xC0, 1, &hb, &tok(2, 0), room, 2));
    let mut c = VoiceClient::new(&tok(2, 0), room, 2, 0xC0, T0);
    assert_eq!(events(&mut c, &o, addr(2)), vec![ClientEvent::Reject(reject::PROTO)]);
    h.note("HELLO bodies the decoder refuses (sealed with seat 2's key): room id length 0 and 33, a space, DEL, slot 8, flags, reserved, one byte more");
    let r33 = [b'R'; 33];
    let bodies: Vec<Vec<u8>> = vec![
        hello_body(b"", 0, 2, 0, T0, 1, 0),
        hello_body(&r33, 33, 2, 0, T0, 1, 0),
        hello_body(b"ODA 001", 7, 2, 0, T0, 1, 0),
        hello_body(b"ODA\x7f001", 7, 2, 0, T0, 1, 0),
        hello_body(room.as_bytes(), 7, 8, 0, T0, 1, 0),
        hello_body(room.as_bytes(), 7, 2, 1, T0, 1, 0),
        hello_body(room.as_bytes(), 7, 2, 0, T0, 1, 0x0100),
        {
            let mut b = hello_body(room.as_bytes(), 7, 2, 0, T0, 1, 0);
            b.push(0);
            b
        },
        hello_body(room.as_bytes(), 6, 2, 0, T0, 1, 0),
        hello_body(room.as_bytes(), 8, 2, 0, T0, 1, 0),
    ];
    for (i, hb) in bodies.iter().enumerate() {
        let d = sealed(kind::HELLO, 0xC1 + i as u64, 1, hb, &tok(2, 0), room, 2);
        assert!(h.dg(8_000 + i as u64, addr(2), &d).is_empty());
    }
    h.note("headers the parser refuses: session 0, seq 0, version 2, kind 0 and 9, the B2W/2 magic");
    let good = sealed(kind::FRAME, 0xA0, 100, &frame_body(2, frame_flag::START, 1, 0, &[1]), &tok(0, 0), room, 0);
    for (i, (at, val)) in [(4usize, 0u8), (12, 0), (2, 2), (3, 0), (3, 9), (1, 0x57)].iter().enumerate() {
        let mut d = good.clone();
        if *at == 4 {
            d[4..12].copy_from_slice(&[0; 8]);
        } else if *at == 12 {
            d[12..16].copy_from_slice(&[0; 4]);
        } else {
            d[*at] = *val;
        }
        h.dg(9_000 + i as u64, addr(0), &d);
    }
    h.note("A's session is intact: its genuine frame is accepted (no other live member: B left, C was refused)");
    h.dg(9_100, addr(0), &good);
    let _ = &mut a;
}

fn unknown(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(2, 0));
    h.room(1_001, "ODA-002", &[(0, tok(0, 9))]);
    h.note("a room that does not exist, an empty seat, frames/pings/byes of sessions that never said HELLO");
    let mut x = VoiceClient::new(&tok(0, 0), "ODA-404", 0, 0x404, T0);
    h.dg(2_000, addr(0), &x.hello(2_000));
    let mut y = VoiceClient::new(&tok(5, 0), room, 5, 0x505, T0);
    h.dg(2_001, addr(5), &y.hello(2_001));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA1, T0);
    h.dg(2_002, addr(0), &a.frame(2_002, 1, frame_flag::START, 1, &[1]));
    h.dg(2_003, addr(0), &a.ping(1, false));
    h.dg(2_004, addr(0), &a.bye());
    h.note("A joins; seat 1 is taken by a new player (new token): the old player's key is unknown now");
    h.dg(3_000, addr(0), &a.hello(3_000));
    h.room(3_100, room, &[(0, tok(0, 0)), (1, tok(1, 1))]);
    let mut old_b = VoiceClient::new(&tok(1, 0), room, 1, 0xB1, T0);
    assert!(h.dg(3_200, addr(1), &old_b.hello(3_200)).is_empty());
    let mut new_b = VoiceClient::new(&tok(1, 1), room, 1, 0xB2, T0);
    h.dg(3_300, addr(1), &new_b.hello(3_300));
    h.note("a HELLO carrying A's live session id for another seat: refused (bad), A's session stays");
    let mut clash = VoiceClient::new(&tok(1, 1), room, 1, 0xA1, T0);
    h.dg(3_400, addr(7), &clash.hello(3_400));
    h.note("A's keys with a session id the hub does not know; the right token for the wrong room");
    h.dg(3_500, addr(0), &sealed(kind::PING, 0xA9, 1, &v::ping_body(1, false), &tok(0, 0), room, 0));
    let mut wrong_room = VoiceClient::new(&tok(0, 0), "ODA-002", 0, 0xA2, T0);
    h.dg(3_600, addr(0), &wrong_room.hello(3_600));
    h.note("A and the new B talk");
    h.dg(4_000, addr(1), &new_b.frame(4_000, 1, frame_flag::START, 3, &[3; 10]));
    h.dg(4_020, addr(0), &a.ping(5, true));
}

fn replay(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(2, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA0, T0);
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0xB0, T0);
    let hello_a = a.hello(2_000);
    h.dg(2_000, addr(0), &hello_a);
    h.dg(2_001, addr(1), &b.hello(2_001));
    h.note("a frame twice: the second is a replay");
    let f2 = a.frame(3_000, 1, frame_flag::START, 1, &[1, 1]);
    h.dg(3_000, addr(0), &f2);
    h.dg(3_001, addr(0), &f2);
    let f3 = a.frame(3_020, 2, 0, 1, &[2, 2]);
    h.dg(3_020, addr(0), &f3);
    h.note("seq jumps to 80: seq 3 is older than the 64-wide window; 79 (unseen, in the window) passes");
    h.dg(3_040, addr(0), &sealed(kind::FRAME, 0xA0, 80, &frame_body(3, 0, 1, 0, &[3]), &tok(0, 0), room, 0));
    h.dg(3_060, addr(0), &f3);
    h.dg(3_080, addr(0), &sealed(kind::FRAME, 0xA0, 79, &frame_body(4, 0, 1, 0, &[4]), &tok(0, 0), room, 0));
    h.dg(3_081, addr(0), &sealed(kind::FRAME, 0xA0, 79, &frame_body(4, 0, 1, 0, &[4]), &tok(0, 0), room, 0));
    h.note("an older datagram from a new address does not move the session; the newest one from another IP does not either");
    h.note("while A's address is alive (SEC1-14: dropped, no answer)");
    h.dg(3_100, addr(7), &sealed(kind::FRAME, 0xA0, 78, &frame_body(5, 0, 1, 0, &[5]), &tok(0, 0), room, 0));
    h.dg(3_120, addr(1), &b.ping(1, false));
    let o = h.dg(3_130, addr(1), &b.frame(3_130, 1, frame_flag::START, 1, &[9]));
    assert!(o.iter().all(|x| x.dst == addr(0)), "A's address did not move");
    h.dg(3_140, addr(7), &sealed(kind::PING, 0xA0, 81, &v::ping_body(2, false), &tok(0, 0), room, 0));
    h.note("A's first HELLO replayed into the live session: a replay (no WELCOME)");
    h.dg(3_200, addr(0), &hello_a);
    h.note("A says BYE; its first HELLO replayed now opens the session again (same client time: not stale), and the");
    h.note("old frame seq 2 passes the new window (hub.rs behaviour, recorded as finding VH-2)");
    h.dg(3_300, addr(7), &sealed(kind::BYE, 0xA0, 82, &v::code_body(bye::QUIT), &tok(0, 0), room, 0));
    h.dg(3_400, addr(0), &hello_a);
    h.dg(3_401, addr(0), &f2);
    h.note("B: a PING sealed twice with the same seq");
    let p = sealed(kind::PING, 0xB0, 50, &v::ping_body(7, false), &tok(1, 0), room, 1);
    h.dg(3_500, addr(1), &p);
    h.dg(3_501, addr(1), &p);
}

/// SEC1-14 (3.5): the session's address and the move to another IP (see hub.rs `note_path`).
fn path(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(3, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA0, T0);
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0xB0, T0);
    let mut c = VoiceClient::new(&tok(2, 0), room, 2, 0xC0, T0);
    h.dg(2_000, addr(0), &a.hello(2_000));
    h.dg(2_001, addr(1), &b.hello(2_001));
    h.dg(2_002, addr(2), &c.hello(2_002));
    h.note("another IP while A's address is alive: not adopted, no answer");
    h.dg(3_000, addr(7), &a.ping(1, false));
    h.note("another port of A's IP (a NAT mapping moved): adopted, the PONG follows it");
    let moved_port = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 0, 0, 1)), 51000);
    h.dg(4_000, moved_port, &a.ping(2, false));
    h.note("another IP after 4 s of silence on A's address: adopted but unvalidated (audio to it held to 3x what it sent)");
    let t = 4_000 + 4_000_001;
    h.dg(t, addr(7), &a.ping(3, false));
    h.note("B talks: a 60-byte Opus frame does not fit A's budget (nothing to A); C hears it");
    h.dg(t + 1_000, addr(1), &b.frame(t + 1_000, 1, frame_flag::START, 1, &[7; 60]));
    h.note("8 datagrams from the new address over more than 5 s validate it: B's next frame reaches A");
    let mut tt = t + 1_000;
    for i in 0..8u32 {
        tt += 800_000;
        h.dg(tt, addr(7), &a.ping(10 + i, false));
    }
    tt += 1_000;
    h.dg(tt, addr(1), &b.frame(tt, 2, 0, 1, &[7; 60]));
    h.note("SEC1-12 (dedicated cfg, 15 min): a HELLO far ahead of the clock is refused (REJECT STALE), never stored");
    let mut d = VoiceClient::new(&tok(1, 0), room, 1, 0xD0, 9_999_999_999_999);
    h.dg(tt + 1_000, addr(5), &d.hello(tt + 1_000));
}

/// SEC5-REV-1: LAN mode (default cfg, no future bound): a HELLO whose client time is a century ahead of the host's clock
/// is accepted (WELCOME); the host's own clock is often the wrong one.
fn lan_clock(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(2, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA0, 9_999_999_999_999);
    h.note("a client time a century ahead of the host clock: accepted, WELCOME");
    h.dg(2_000, addr(0), &a.hello(2_000));
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0xB0, 1);
    h.note("a client time far behind the host clock: accepted too");
    h.dg(2_001, addr(1), &b.hello(2_001));
    h.note("both keep the session: pings and a frame");
    for i in 0..6u32 {
        h.dg(3_000 + 1_000 * i as u64, addr(0), &a.ping(1 + i, false));
        h.dg(3_500 + 1_000 * i as u64, addr(1), &b.ping(1 + i, false));
    }
    h.dg(10_000, addr(0), &a.frame(10_000, 1, frame_flag::START, 1, &[7; 40]));
}

fn oversize(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(2, 0));
    let mut a = VoiceClient::new(&tok(0, 0), room, 0, 0xA0, T0);
    let mut b = VoiceClient::new(&tok(1, 0), room, 1, 0xB0, T0);
    h.dg(2_000, addr(0), &a.hello(2_000));
    h.dg(2_001, addr(1), &b.hello(2_001));
    h.note("sizes the parser refuses before reading: 641, 1500, 23, 2, 1 and 0 bytes");
    let mut big = a.frame(3_000, 1, 0, 1, &[0x55; 400]);
    big.resize(641, 0xEE);
    h.dg(3_000, addr(0), &big);
    big.resize(1500, 0xEE);
    h.dg(3_001, addr(0), &big);
    h.dg(3_002, addr(0), &big[..23]);
    h.dg(3_003, addr(0), &[0xB2, 0x56]);
    h.dg(3_004, addr(0), &[0xB2]);
    h.dg(3_005, addr(0), &[]);
    h.note("the largest frame (400 bytes of Opus) is forwarded; 401, 590 and 596 (a 640-byte B2V/2 datagram) are refused after authentication");
    h.dg(3_100, addr(0), &a.frame(3_100, 2, frame_flag::START, 1, &[0x42; 400]));
    for (i, n) in [401usize, 590, 596].iter().enumerate() {
        let d = sealed(kind::FRAME, 0xA0, 10 + i as u32, &frame_body(3, 0, 1, 0, &vec![0x43; *n]), &tok(0, 0), room, 0);
        assert!(d.len() <= 640);
        h.dg(3_200 + i as u64, addr(0), &d);
    }
    h.note("a sealed 641-byte datagram (597 bytes of Opus) is refused by its size alone");
    let d = sealed(kind::FRAME, 0xA0, 20, &frame_body(4, 0, 1, 0, &[0x44; 597]), &tok(0, 0), room, 0);
    assert_eq!(d.len(), 641);
    h.dg(3_300, addr(0), &d);
    h.note("room ids: 32 characters is the longest (no such room: unknown); 33 is malformed");
    let r32 = "R".repeat(32);
    let mut c = VoiceClient::new(&tok(0, 0), &r32, 0, 0xC0, T0);
    h.dg(3_400, addr(2), &c.hello(3_400));
    let hb = hello_body(&[b'R'; 33], 33, 0, 0, T0, 1, 0);
    h.dg(3_401, addr(2), &sealed(kind::HELLO, 0xC1, 1, &hb, &tok(0, 0), room, 0));
    h.note("a room-id length byte past the end of the datagram");
    let hb = hello_body(room.as_bytes(), 200, 0, 0, T0, 1, 0);
    h.dg(3_402, addr(2), &sealed(kind::HELLO, 0xC2, 1, &hb, &tok(0, 0), room, 0));
}

fn rate(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(6, 0));
    h.note("HELLO limit (burst 3, no refill): three forged HELLOs from 10.0.0.10 use its burst; a genuine one from there is limited");
    for i in 0..3u64 {
        let mut evil = VoiceClient::new("not-the-token", room, 0, 0xE0 + i, T0);
        h.dg(2_000 + i, addr(9), &evil.hello(2_000));
    }
    let mut f = VoiceClient::new(&tok(5, 0), room, 5, 0xF5, T0);
    h.dg(2_010, addr(9), &f.hello(2_010));
    h.note("four seats from their own addresses: sessions 4 = max_sessions; a fifth gets REJECT FULL");
    let mut cs: Vec<VoiceClient> = (0..5u8).map(|s| VoiceClient::new(&tok(s, 0), room, s, 0x100 + s as u64, T0)).collect();
    for s in 0..5u8 {
        let d = cs[s as usize].hello(3_000);
        let o = h.dg(3_000 + s as u64, addr(s), &d);
        if s == 4 {
            assert_eq!(events(&mut cs[4], &o, addr(4)), vec![ClientEvent::Reject(reject::FULL)]);
        }
    }
    h.note("member packet cap: 40 frames from A at one instant: 30 (the burst) pass, 10 are dropped");
    for i in 1..=40u32 {
        let d = cs[0].frame(100_000, i, if i == 1 { frame_flag::START } else { 0 }, 1, &[0x11; 60]);
        h.dg(100_000, addr(0), &d);
    }
    h.note("member byte cap: B streams 400-byte frames every 20 ms for 1.6 s (21.8 kB/s against 8 kB/s and a 16 kB burst)");
    for i in 1..=80u32 {
        let t = 1_000_000 + 20_000 * i as u64;
        let d = cs[1].frame(t, i, if i == 1 { frame_flag::START } else { 0 }, 2, &[0x22; 400]);
        h.dg(t, addr(1), &d);
    }
    h.note("speaker cap 2: B and A talk, C's START is dropped; B's END frees a place; then a silent speaker's 400 ms hold");
    let t = 5_000_000;
    h.dg(t, addr(1), &cs[1].frame(t, 100, frame_flag::START, 1, &[1]));
    h.dg(t + 1, addr(0), &cs[0].frame(t + 1, 100, frame_flag::START, 1, &[1]));
    h.dg(t + 2, addr(2), &cs[2].frame(t + 2, 1, frame_flag::START, 1, &[1]));
    h.dg(t + 3, addr(1), &cs[1].frame(t + 3, 101, frame_flag::END, 0, &[]));
    h.dg(t + 4, addr(2), &cs[2].frame(t + 4, 2, frame_flag::START, 1, &[2]));
    h.dg(t + 5, addr(3), &cs[3].frame(t + 5, 1, frame_flag::START, 1, &[3]));
    h.dg(t + 500_000, addr(3), &cs[3].frame(t + 500_000, 2, frame_flag::START, 1, &[3]));
    h.dg(t + 500_100, addr(0), &cs[0].ping(1, true));
}

fn caps_room(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(8, 0));
    let mut cs: Vec<VoiceClient> = (0..8u8).map(|s| VoiceClient::new(&tok(s, 0), room, s, 0x200 + s as u64, T0)).collect();
    for s in 0..8u8 {
        let d = cs[s as usize].hello(2_000);
        h.dg(2_000 + s as u64, addr(s), &d);
    }
    h.note("room egress 8 kbps (1 kB/s, 2 kB burst): 3 frames at one instant, 7 copies of 100 bytes each: the 20th copy");
    h.note("takes the last 100 bytes of the burst exactly, the 21st is over the cap");
    for i in 1..=3u32 {
        let d = cs[0].frame(5_000, 100 + i, if i == 1 { frame_flag::START } else { 0 }, 1, &[0x31; 62]);
        h.dg(5_000, addr(0), &d);
    }
    h.note("then A's frames every 20 ms run on the refill only");
    for i in 1..=12u32 {
        let t = 10_000 + 20_000 * i as u64;
        let d = cs[0].frame(t, i, if i == 1 { frame_flag::START } else { 0 }, 1, &[0x33; 100]);
        h.dg(t, addr(0), &d);
    }
    h.note("after 2 s the budget refilled");
    h.dg(2_500_000, addr(0), &cs[0].frame(2_500_000, 13, 0, 1, &[0x33; 100]));
}

fn caps_global(h: &mut H) {
    h.note("server egress 8 kbps across two rooms: the second room's frames hit the global cap");
    for (r, base) in [("ODA-001", 0u8), ("ODA-002", 4u8)] {
        let m: Vec<(u8, String)> = (0..4u8).map(|s| (s, tok(s + base, 0))).collect();
        h.room(1_000 + base as u64, r, &m);
    }
    let mut cs: Vec<(VoiceClient, SocketAddr)> = Vec::new();
    for (r, base) in [("ODA-001", 0u8), ("ODA-002", 4u8)] {
        for s in 0..4u8 {
            let c = VoiceClient::new(&tok(s + base, 0), r, s, 0x300 + (s + base) as u64, T0);
            cs.push((c, addr(s + base)));
        }
    }
    for i in 0..8usize {
        let (c, a) = &mut cs[i];
        let d = c.hello(2_000);
        h.dg(2_000 + i as u64, *a, &d);
    }
    for k in 1..=8u32 {
        let t = 10_000 + 20_000 * k as u64;
        for i in [0usize, 4] {
            let (c, a) = &mut cs[i];
            let d = c.frame(t, k, if k == 1 { frame_flag::START } else { 0 }, 1, &[0x44; 120]);
            let a = *a;
            h.dg(t + i as u64, a, &d);
        }
    }
}

fn leave(h: &mut H) {
    let room = "ODA-001";
    h.room(1_000, room, &members(4, 0));
    let mut cs: Vec<VoiceClient> = (0..4u8).map(|s| VoiceClient::new(&tok(s, 0), room, s, 0x400 + s as u64, T0)).collect();
    for s in 0..4u8 {
        let d = cs[s as usize].hello(2_000);
        h.dg(2_000 + s as u64, addr(s), &d);
    }
    h.note("seat 3 leaves the room in the lobby: BYE REMOVED to it; C's frames reach A and B only; D's frames are unknown");
    let o = h.room(3_000, room, &members(3, 0));
    assert_eq!(events(&mut cs[3], &o, addr(3)), vec![ClientEvent::Bye(bye::REMOVED)]);
    h.dg(3_100, addr(2), &cs[2].frame(3_100, 1, frame_flag::START, 5, &[5; 30]));
    h.dg(3_120, addr(3), &cs[3].frame(3_120, 1, frame_flag::START, 5, &[6; 30]));
    h.note("a new player takes seat 3 (no session yet: nothing to send)");
    h.room(3_200, room, &[(0, tok(0, 0)), (1, tok(1, 0)), (2, tok(2, 0)), (3, tok(3, 1))]);
    h.note("seat 0 again with an older client time: REJECT STALE; a newer one replaces the live session (BYE REPLACED)");
    let mut old = VoiceClient::new(&tok(0, 0), room, 0, 0x4F0, T0 - 1);
    let o = h.dg(4_000, addr(8), &old.hello(4_000));
    assert_eq!(events(&mut old, &o, addr(8)), vec![ClientEvent::Reject(reject::STALE)]);
    let mut newer = VoiceClient::new(&tok(0, 0), room, 0, 0x4F1, T0 + 5_000);
    let o = h.dg(4_100, addr(8), &newer.hello(4_100));
    assert!(events(&mut cs[0], &o, addr(0)).contains(&ClientEvent::Bye(bye::REPLACED)));
    h.note("seat 1 changes hands (new token): B's session is removed and the seat's client time resets");
    h.room(4_200, room, &[(0, tok(0, 0)), (1, tok(1, 1)), (2, tok(2, 0)), (3, tok(3, 1))]);
    let mut b2 = VoiceClient::new(&tok(1, 1), room, 1, 0x4B2, 5);
    h.dg(4_300, addr(1), &b2.hello(4_300));
    h.note("directory entries the hub ignores: an empty token, a slot past 7; seat 2's empty token removes C");
    h.room(4_400, room, &[(0, tok(0, 0)), (1, tok(1, 1)), (2, String::new()), (9, tok(9, 0))]);
    h.note("timeouts: nothing heard for 15 s ends a session silently");
    h.dg(10_000_000, addr(1), &b2.ping(1, false));
    h.poll(16_000_000);
    h.poll(25_000_001);
    h.note("the new seat-0 client says HELLO again after its timeout: a new session (its client time is not older)");
    h.dg(26_000_000, addr(8), &newer.hello(26_000_000));
    h.note("the lobby closes the room: BYE REMOVED to every live session; a HELLO to it is unknown");
    h.close(27_000_000, room);
    h.dg(27_100_000, addr(8), &newer.hello(27_100_000));
    h.close(27_200_000, "ODA-404");
}

type Scenario = (&'static str, fn() -> HubConfig, fn(&mut H));

fn scenarios() -> Vec<Scenario> {
    vec![
        ("normal", HubConfig::default, normal),
        ("forged", HubConfig::default, forged),
        ("unknown", HubConfig::default, unknown),
        ("replay", HubConfig::default, replay),
        ("path", || HubConfig { hello_future_ms: blt2_net::relay::HELLO_FUTURE_MS, ..HubConfig::default() }, path),
        ("lan_clock", HubConfig::default, lan_clock),
        ("oversize", HubConfig::default, oversize),
        ("rate", || HubConfig { max_speakers: 2, hello_burst: 3.0, hello_per_s: 0.0, max_sessions: 4, ..HubConfig::default() }, rate),
        ("caps_room", || HubConfig { room_kbps: 8, member_kbps: 10_000, member_pps: 10_000.0, ..HubConfig::default() }, caps_room),
        ("caps_global", || HubConfig { global_kbps: 8, member_kbps: 10_000, member_pps: 10_000.0, ..HubConfig::default() }, caps_global),
        ("leave", HubConfig::default, leave),
    ]
}

/// Writes voice_<name>.txt for every scenario (or the one named).
pub fn gen_all(dir: &std::path::Path, only: Option<&str>) {
    for (name, cfg, f) in scenarios() {
        if only.is_some_and(|o| o != name) {
            continue;
        }
        // three hub instances (three HELLO-table hash keys): the transcript must not depend on them
        let mut texts = Vec::new();
        for _ in 0..3 {
            let mut h = H::new(name, cfg());
            f(&mut h);
            h.line("end");
            texts.push(h.t);
        }
        assert!(texts.iter().all(|t| *t == texts[0]), "voice scenario {} depends on the HELLO table's hash", name);
        let mut o = Out::new(
            match name {
                "normal" => "voice_normal",
                "forged" => "voice_forged",
                "unknown" => "voice_unknown",
                "replay" => "voice_replay",
                "path" => "voice_path",
                "lan_clock" => "voice_lan_clock",
                "oversize" => "voice_oversize",
                "rate" => "voice_rate",
                "caps_room" => "voice_caps_room",
                "caps_global" => "voice_caps_global",
                "leave" => "voice_leave",
                _ => unreachable!(),
            },
            "a transcript of the Rust VoiceHub (voice_vec.rs; ctest lansrv_voice replays it byte for byte)",
        );
        o.text.push_str(&texts[0]);
        let path = dir.join(format!("{}.txt", o.name));
        std::fs::write(&path, &o.text).expect("write vectors");
        println!("{}: {} lines", path.display(), o.text.lines().count());
    }
}

/// voice_dir.txt: the lobby's voice directory (lobby.rs voice_sync) next to its responses.
pub fn gen_dir() -> Out {
    let mut o = Out::new("voice_dir", "lobby.rs voice_sync: the voice directory each lobby request causes (LAN mode)");
    crate::lobby_vec::voice_dir_sessions(&mut o);
    o
}

#[allow(dead_code)]
fn _kinds_used() -> [u8; 3] {
    [kind::HELLO, v::frame_flag::ALL, bye::TIMEOUT]
}
