//! lobby.txt: lobby transcripts (net/blt2-net src/lobby.rs + lobby_party.rs, LAN mode), request line in,
//! response line out, exactly as lobby::handle_conn turns them (UTF-8 check, trim, serde parse, handle, the V22
//! extension, serde out). A fake relay answers OpenRoom with ids 1, 2, ... and records the lobby's relay
//! commands. Random tokens and tickets are placeholders: the k-th player_token issued is `$T<k>` (requests use
//! it), every ticket is `$K`.
//!   cfg <local_ip> <party 0|1>                         (a new lobby and relay)
//!   req <peer ip> <json line>                          (or reqx <peer ip> <hex bytes> for raw bytes)
//!   resp <json line>
//!   relay <cmd> | <cmd> ...                            (relay commands that request caused, if any)
//!   ev member <rr> <slot> <state> <rtt> | ev empty <rr> | ev member_left <rr> <slot> | ev slow_mark <rr> <m0,..,m7>
//!                                                          (relay events into the lobby)
//! Timing: everything runs well inside the 25 s stale limit and the rate refills (time-free).

use std::net::IpAddr;
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};

use blt2_net::lobby::{Lobby, LobbyConfig};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::lobby::*;
use blt2_net::proto::wire::mode;
use blt2_net::relay::RelayEvent;
use blt2_net::rng::Rng;
use blt2_net::server::RelayCmd;
use blt2_net::voice::hub::VoiceCmd;

use crate::{hexs, Out};

struct Srv {
    lobby: Lobby,
    tx: Sender<RelayCmd>,
    log: Arc<Mutex<Vec<String>>>,
    tokens: Vec<String>,
    /// 3.5 LANSRV-PAR (lobby_rejoin.txt): return keys ($R<k>) and spectator tokens ($S<k>) as placeholders, and the
    /// request line's extension fields (watch, engine: proto/lobby.rs request_ext) handed to the lobby (handle_ext)
    keys: Vec<String>,
    stoks: Vec<String>,
    /// SEC-3 (SEC1-02): the seats' voice keys ($V<k>, random per room and per match on both servers)
    vkeys: Vec<String>,
    /// 3.5 SEC-8 (lobby_private.txt): the private rooms' join codes ($C<k> exact, $L<k> typed loosely: lower case with a dash)
    codes: Vec<String>,
    ext: bool,
    /// voice_dir.txt only (voice_vec.rs): the lobby's voice directory; None writes no `voice` lines (lobby.txt)
    voice: Option<Receiver<VoiceCmd>>,
}

fn relay_thread() -> (Sender<RelayCmd>, Arc<Mutex<Vec<String>>>) {
    let (tx, rx) = channel::<RelayCmd>();
    let log = Arc::new(Mutex::new(Vec::new()));
    let l2 = log.clone();
    std::thread::spawn(move || {
        let mut next = 1u32;
        while let Ok(cmd) = rx.recv() {
            match cmd {
                RelayCmd::OpenRoom { name, members, reply, hostmig, .. } => {
                    if name == "__sync__" {
                        let _ = reply.send(0);
                        continue;
                    }
                    let m: Vec<String> = members.iter().map(|(_, s, r)| format!("{}:{}", s, r)).collect();
                    // the C++ StubRelay's line: " hostmig" for a room with host migration (only lobby_rejoin.txt opens one)
                    let hm = if hostmig == Some(true) { " hostmig" } else { "" };
                    l2.lock().unwrap().push(format!("open {} {}{}", name, if m.is_empty() { "-".into() } else { m.join(",") }, hm));
                    let _ = reply.send(next);
                    next += 1;
                }
                RelayCmd::CloseRoom(id) => l2.lock().unwrap().push(format!("close {}", id)),
                RelayCmd::SetVirtuals { room, virtuals } => {
                    let v: Vec<String> =
                        virtuals.iter().map(|x| format!("{}:{}:{}:{}", x.slot, x.owner_slot, x.name, x.color)).collect();
                    l2.lock().unwrap().push(format!("virtuals {} {}", room, if v.is_empty() { "-".into() } else { v.join(",") }));
                }
                RelayCmd::Snapshot(_) => {}
                // the room's talker count for voice (3.7; no lobby vector line: the generator only has to build again, 3.7 M-DONUS)
                RelayCmd::VoiceTalk { .. } => {}
                // 3.7 P-LANCAST: only a dedicated lobby opens a cast room (no LAN lobby vector line)
                RelayCmd::CastSource { .. } => {}
                // v3.1 LCAP: the room's own ceiling
                RelayCmd::SetRoomLMax { room, l_max } => l2.lock().unwrap().push(format!("lmax {} {}", room, l_max)),
                // 3.5 LANSRV-PAR (lobby_rejoin.txt): the match return of a LAN room; a LAN lobby never adds a plain
                // spectator
                RelayCmd::SetSpect { room, watch8, host_engine } => {
                    l2.lock().unwrap().push(format!("spect {} {} {}", room, hexs(&watch8), host_engine))
                }
                RelayCmd::AddRejoiner { room, spect, aid, .. } => l2.lock().unwrap().push(format!("rejoin {} {} {}", room, spect, aid)),
                RelayCmd::TakerName { .. } => unreachable!("a LAN lobby never records replays"),
                RelayCmd::RemoveSpectator { room, spect } => l2.lock().unwrap().push(format!("unspect {} {}", room, spect)),
                // 3.6 DURUM-LANSRV (lobby_seed.txt): the match parent's uploader registration and the seed roles; a LAN
                // lobby adds no other plain spectator
                RelayCmd::AddSpectator { room, spect, .. } => l2.lock().unwrap().push(format!("addspect {} {}", room, spect)),
                RelayCmd::SeedRole { room, spect, role } => l2.lock().unwrap().push(format!("seedrole {} {} {}", room, spect, role)),
                RelayCmd::SeedAnswer { room, spect, accept } => {
                    l2.lock().unwrap().push(format!("seedanswer {} {} {}", room, spect, accept))
                }
                RelayCmd::SetSpectSim { .. } => {} // REPLAY-SIMID: a LAN room stores no match (no vector sends a sim)
            }
        }
    });
    (tx, log)
}

impl Srv {
    fn new(o: &mut Out, local: &str, party: bool) -> Srv {
        let mut cfg = LobbyConfig::new(mode::LAN, local.to_string());
        cfg.party = party;
        // V3-HOSTMIG F2 off, as the C++ replay's first pass (the capless requests answer the same with it on;
        // ctest replays them both ways; stage 2's golden transcripts cover host migration)
        cfg.hostmig = false;
        let (tx, log) = relay_thread();
        o.line(&format!("cfg {} {}", local, party as u8));
        Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: false, voice: None }
    }

    /// 3.5 LANSRV-PAR: a LAN lobby with the match return (blt2-server `--mode lan --rejoin on`: spectate and rejoin on),
    /// host migration as asked; the extension fields of every request line reach the lobby.
    fn new_rejoin(o: &mut Out, local: &str, hostmig: bool) -> Srv {
        let mut cfg = LobbyConfig::new(mode::LAN, local.to_string());
        cfg.party = false;
        cfg.hostmig = hostmig;
        cfg.spectate = true;
        cfg.rejoin = true;
        let (tx, log) = relay_thread();
        o.line(&format!("cfg {} 0 rejoin {}", local, hostmig as u8));
        Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: true, voice: None }
    }

    /// 3.5 BOT-2: a LAN lobby with the match return and (when `takeover`) BOT-1's takeover (blt2-server `--mode lan
    /// --rejoin on [--takeover on]`), host migration as asked.
    fn new_take(o: &mut Out, local: &str, hostmig: bool, takeover: bool) -> Srv {
        let mut cfg = LobbyConfig::new(mode::LAN, local.to_string());
        cfg.party = false;
        cfg.hostmig = hostmig;
        cfg.spectate = true;
        cfg.rejoin = true;
        cfg.takeover = takeover;
        let (tx, log) = relay_thread();
        o.line(&format!("cfg {} 0 take {} {}", local, hostmig as u8, takeover as u8));
        Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: true, voice: None }
    }

    /// 3.6 DURUM-LANSRV: a LAN lobby with the match return, BOT-1's takeover and (when `seed`) the round-start state
    /// (blt2-lansrv `--rejoin on --takeover on [--seed on]`), host migration as asked.
    fn new_seed(o: &mut Out, local: &str, hostmig: bool, seed: bool) -> Srv {
        let mut cfg = LobbyConfig::new(mode::LAN, local.to_string());
        cfg.party = false;
        cfg.hostmig = hostmig;
        cfg.spectate = true;
        cfg.rejoin = true;
        cfg.takeover = true;
        cfg.seed = seed;
        let (tx, log) = relay_thread();
        o.line(&format!("cfg {} 0 seed {} {}", local, hostmig as u8, seed as u8));
        Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: true, voice: None }
    }

    /// V3-VOICE: hand the lobby a voice directory (lobby.rs set_voice) and write what it sends.
    fn with_voice(&mut self, o: &mut Out) {
        let (tx, rx) = channel();
        self.lobby.set_voice(tx);
        self.voice = Some(rx);
        self.voice_lines(o);
    }

    /// The voice directory commands since the last call, as `voice ...` lines (sorted: lobby.rs walks a HashMap).
    fn voice_lines(&mut self, o: &mut Out) {
        let Some(rx) = self.voice.as_ref() else { return };
        let mut cmds: Vec<VoiceCmd> = rx.try_iter().collect();
        // number new keys in the printed order (3.7 V-YAYIN): numbering in channel order made $V<k> depend on lobby.rs's
        // HashMap walk when two rooms got new keys in one batch (the C++ test numbers them in the sorted order)
        cmds.sort_by(|a, b| {
            let key = |c: &VoiceCmd| match c {
                VoiceCmd::Room { room_id, .. } => (1, room_id.clone()),
                VoiceCmd::CloseRoom(id) => (0, id.clone()),
            };
            key(a).cmp(&key(b))
        });
        let mut lines: Vec<String> = cmds
            .iter()
            .map(|c| match c {
                VoiceCmd::Room { room_id, members } => {
                    let m: Vec<String> = members
                        .iter()
                        .map(|(slot, t)| {
                            // SEC-3: the directory carries voice keys (never tokens): $V<k>, first seen first
                            let k = match self.vkeys.iter().position(|x| x == t) {
                                Some(k) => k,
                                None => {
                                    self.vkeys.push(t.clone());
                                    self.vkeys.len() - 1
                                }
                            };
                            format!("{}:$V{}", slot, k)
                        })
                        .collect();
                    format!("voice room {} {}", room_id, if m.is_empty() { "-".to_string() } else { m.join(",") })
                }
                VoiceCmd::CloseRoom(id) => format!("voice close {}", id),
            })
            .collect();
        lines.sort();
        for l in lines {
            o.line(&l);
        }
    }

    /// Wait until the fake relay processed everything the lobby sent, then take its log.
    fn relay_log(&mut self) -> Vec<String> {
        let (rtx, rrx) = channel();
        let _ = self.tx.send(RelayCmd::OpenRoom {
            name: "__sync__".into(),
            members: Vec::<(Ticket, u8, u8)>::new(),
            ttl_us: 0,
            dev: false,
            hostmig: None,
            reply: rtx,
        });
        let _ = rrx.recv();
        std::mem::take(&mut *self.log.lock().unwrap())
    }

    fn subst_in(&self, line: &str) -> String {
        let mut s = line.to_string();
        // longest index first ($T12 before $T1)
        for k in (0..self.tokens.len()).rev() {
            s = s.replace(&format!("$T{}", k), &self.tokens[k]);
        }
        for k in (0..self.keys.len()).rev() {
            s = s.replace(&format!("$R{}", k), &self.keys[k]);
        }
        for k in (0..self.stoks.len()).rev() {
            s = s.replace(&format!("$S{}", k), &self.stoks[k]);
        }
        for k in (0..self.codes.len()).rev() {
            let c = &self.codes[k];
            s = s.replace(&format!("$C{}", k), c);
            s = s.replace(&format!("$L{}", k), &format!("{}-{}", c[..3].to_lowercase(), c[3..].to_lowercase()));
        }
        s
    }

    /// 3.5 LANSRV-PAR: every `"<field>":"<value>"` of `field` replaced by its placeholder from `table` (`ph` + index)
    fn subst_field(s: &str, field: &str, table: &mut Vec<String>, ph: &str) -> String {
        let key = format!("\"{}\":\"", field);
        let mut out = String::new();
        let mut rest = s;
        while let Some(p) = rest.find(&key) {
            let a = p + key.len();
            let Some(e) = rest[a..].find('"') else { break };
            let v = rest[a..a + e].to_string();
            let k = match table.iter().position(|t| *t == v) {
                Some(k) => k,
                None => {
                    table.push(v);
                    table.len() - 1
                }
            };
            out.push_str(&rest[..a]);
            out.push_str(&format!("{}{}", ph, k));
            rest = &rest[a + e..];
        }
        out.push_str(rest);
        out
    }

    fn subst_out(&mut self, line: &str) -> String {
        let mut s = line.to_string();
        let key = "\"player_token\":\"";
        if let Some(p) = s.find(key) {
            let a = p + key.len();
            if let Some(e) = s[a..].find('"') {
                let tok = s[a..a + e].to_string();
                let k = match self.tokens.iter().position(|t| *t == tok) {
                    Some(k) => k,
                    None => {
                        self.tokens.push(tok.clone());
                        self.tokens.len() - 1
                    }
                };
                s = format!("{}$T{}{}", &s[..a], k, &s[a + e..]);
            }
        }
        s = Self::subst_field(&s, "voice_key", &mut self.vkeys, "$V"); // SEC-3
        s = Self::subst_field(&s, "join_code", &mut self.codes, "$C"); // SEC-8
        if self.ext {
            s = Self::subst_field(&s, "rejoin", &mut self.keys, "$R");
            s = Self::subst_field(&s, "key", &mut self.keys, "$R");
            s = Self::subst_field(&s, "spect_token", &mut self.stoks, "$S");
        }
        let tk = "\"ticket\":\"b2t1.";
        while let Some(p) = s.find(tk) {
            let a = p + "\"ticket\":\"".len();
            let e = s[a..].find('"').unwrap();
            s = format!("{}$K{}", &s[..a], &s[a + e..]);
        }
        s
    }

    /// One request as handle_conn processes it (minus the line cap and strikes, which are the IO shell's).
    fn req_bytes(&mut self, o: &mut Out, ip: &str, bytes: &[u8], raw: bool) {
        let peer: IpAddr = ip.parse().unwrap();
        if raw {
            o.line(&format!("reqx {} {}", ip, hexs(bytes)));
        } else {
            o.line(&format!("req {} {}", ip, std::str::from_utf8(bytes).unwrap()));
        }
        let real = if raw { bytes.to_vec() } else { self.subst_in(std::str::from_utf8(bytes).unwrap()).into_bytes() };
        let resp: ServerResponseExt = match std::str::from_utf8(&real).ok().and_then(|s| serde_json::from_str::<ClientRequest>(s.trim()).ok()) {
            Some(req) => {
                let seat = blt2_net::lobby::voice_seat(&req);
                let r = if self.ext {
                    let line = std::str::from_utf8(&real).unwrap_or("").trim().to_string();
                    self.lobby.handle_ext(req, request_ext(&line), peer)
                } else {
                    self.lobby.handle(req, peer)
                };
                let mut x = self.lobby.extend(r);
                self.lobby.extend_private(&mut x, &seat); // SEC-8, as lobby.rs process_request
                self.lobby.extend_voice(&mut x, seat); // SEC-3, as lobby.rs process_request
                x
            }
            None => ServerResponse::Error { message: "Gecersiz istek.".into() }.into(),
        };
        let line = serde_json::to_string(&resp).unwrap();
        let shown = self.subst_out(&line);
        o.line(&format!("resp {}", shown));
        let log = self.relay_log();
        if !log.is_empty() {
            o.line(&format!("relay {}", log.join(" | ")));
        }
        self.voice_lines(o);
    }

    fn req(&mut self, o: &mut Out, ip: &str, json: &str) {
        self.req_bytes(o, ip, json.as_bytes(), false);
    }

    fn ev(&mut self, o: &mut Out, ev: RelayEvent) {
        match &ev {
            RelayEvent::RoomEmpty(rr) => o.line(&format!("ev empty {}", rr)),
            RelayEvent::MemberState { room, slot, state, rtt_ms } => o.line(&format!("ev member {} {} {} {}", room, slot, state, rtt_ms)),
            RelayEvent::MemberLeft { room, slot } => o.line(&format!("ev member_left {} {}", room, slot)),   // 3.5 VI-1
            // 3.5 LANSRV-PAR: the relay's seat map, host statue and a returning station's session state
            RelayEvent::SeatMap { room, aids } => {
                o.line(&format!("ev seat_map {} {}", room, aids.iter().map(|m| m.to_string()).collect::<Vec<_>>().join(",")))
            }
            RelayEvent::DsSlots { room, slots } => o.line(&format!("ev ds_slots {} {}", room, slots)),   // 3.7 X-GIRIS
            RelayEvent::HostStatue { room, slot } => o.line(&format!("ev host_statue {} {}", room, slot)),
            RelayEvent::SpectState { room, spect, state } => o.line(&format!("ev spect_state {} {} {}", room, spect, state)),
            // 3.6 A-YERINE-GEC (H-120): a driving session's round trip, into its newcomer entry
            RelayEvent::SpectRtt { room, spect, rtt_ms } => o.line(&format!("ev spect_rtt {} {} {}", room, spect, rtt_ms)),
            // v3.1 B9 (3.5 LANSRV-OZET): the relay's slow-player marks, marks[slot]
            RelayEvent::SlowMark { room, marks } => {
                o.line(&format!("ev slow_mark {} {}", room, marks.iter().map(|m| m.to_string()).collect::<Vec<_>>().join(",")))
            }
            // V3-HOSTMIG F2 events: covered by stage 2's golden transcripts, never sent by these sessions
            _ => unreachable!("not generated here"),
        }
        self.lobby.on_relay_event(&ev);
        let log = self.relay_log();
        if !log.is_empty() {
            o.line(&format!("relay {}", log.join(" | ")));
        }
        self.voice_lines(o);
    }
}

fn q(s: &str) -> String {
    serde_json::to_string(s).unwrap()
}

fn create(name: &str, player: &str) -> String {
    format!("{{\"CreateRoom\":{{\"room_name\":{},\"player_name\":{},\"client_ip_override\":null}}}}", q(name), q(player))
}
fn join(room: &str, player: &str) -> String {
    format!("{{\"JoinRoom\":{{\"room_id\":{},\"player_name\":{},\"client_ip_override\":null}}}}", q(room), q(player))
}
fn slot_req(kind: &str, room: &str, slot: u8, tok: Option<&str>, extra: &str) -> String {
    let t = tok.map_or(String::new(), |t| format!(",\"player_token\":{}", q(t)));
    format!("{{\"{}\":{{\"room_id\":{},\"slot\":{}{}{}}}}}", kind, q(room), slot, extra, t)
}

fn scripted(o: &mut Out) {
    o.line("# basic: create, join to full, ready, chat, start, launches, relay states, match end, leave");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &create("Cuma Aksami", "Ali"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    let names = ["Veli", "Ayşe", "Can", "Deniz", "Ece", "Fatih", "Gül"];
    for (i, n) in names.iter().enumerate() {
        s.req(o, &format!("192.168.1.{}", 30 + i), &join("ODA-001", n));
    }
    s.req(o, "192.168.1.99", &join("ODA-001", "Fazla"));
    s.req(o, "192.168.1.30", &slot_req("SetReady", "ODA-001", 1, Some("$T1"), ",\"ready\":true"));
    s.req(o, "192.168.1.30", &slot_req("SendChat", "ODA-001", 1, Some("$T1"), ",\"message\":\"selam ğüş\""));
    s.req(o, "192.168.1.31", &slot_req("StartGame", "ODA-001", 2, Some("$T2"), ""));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    for k in 0..8u8 {
        s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", k, Some(&format!("$T{}", k)), ""));
    }
    s.req(o, "192.168.1.99", &join("ODA-001", "Gec"));
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 0, state: "connected", rtt_ms: 3 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "stalled", rtt_ms: 40 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.20", &slot_req("LeaveRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.30", &slot_req("StartGame", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::RoomEmpty(2));
    for k in 1..8u8 {
        s.req(o, "192.168.1.20", &slot_req("LeaveRoom", "ODA-001", k, Some(&format!("$T{}", k)), ""));
    }
    s.req(o, "192.168.1.20", "\"ListRooms\"");

    o.line("# tokens and authorisation");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "127.0.0.1", &create("", ""));
    s.req(o, "127.0.0.1", &join("ODA-001", ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 1, Some("$T0"), ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 1, Some("deadbeef"), ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 1, None, ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 5, None, ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-404", 0, Some("$T0"), ""));
    s.req(o, "127.0.0.1", &join("ODA-404-ÇOK-UZUN-BIR-ODA-ADI", "X"));
    s.req(o, "127.0.0.1", &slot_req("LeaveRoom", "ODA-001", 0, Some("$T1"), ""));
    s.req(o, "127.0.0.1", &slot_req("LeaveRoom", "ODA-404", 0, None, ""));
    s.req(o, "127.0.0.1", &slot_req("StartGame", "ODA-001", 1, None, ""));
    s.req(o, "127.0.0.1", &slot_req("SetReady", "ODA-001", 0, None, ",\"ready\":false"));
    s.req(o, "127.0.0.1", &slot_req("LeaveRoom", "ODA-001", 0, None, ""));
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));

    o.line("# text cleaning, defaults, address overrides, garbage lines");
    let mut s = Srv::new(o, "10.0.0.5", false);
    s.req(o, "192.168.1.20", &create("  Oda\u{0007}\n Adı \u{00A0}", "\u{0001}Çok Uzun Oyuncu Adı"));
    s.req(o, "192.168.1.21", "{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"\\u0000\\t\",\"client_ip_override\":\"  10.0.0.9 \"}}");
    s.req(o, "127.0.0.1", "{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Lo\",\"client_ip_override\":\"127.0.0.1\"}}");
    let long_ip = "1".repeat(70);
    s.req(o, "192.168.1.22", &format!("{{\"JoinRoom\":{{\"room_id\":\"ODA-001\",\"player_name\":\"Long\",\"client_ip_override\":{}}}}}", q(&long_ip)));
    s.req(o, "192.168.1.23", "{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"Ext\",\"client_ip_override\":null,\"client_build\":\"v3\",\"net_proto\":2,\"unknown\":[1,2]}}");
    s.req(o, "192.168.1.20", &slot_req("SendChat", "ODA-001", 0, Some("$T0"), &format!(",\"message\":{}", q(&"x".repeat(200)))));
    s.req(o, "192.168.1.20", &slot_req("SendChat", "ODA-001", 0, Some("$T0"), ",\"message\":\"  \\u0007  \""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    for g in ["", "{", "\"Nope\"", "{\"PollRoom\":{}}", "{\"PollRoom\":{\"room_id\":\"ODA-001\",\"slot\":256}}", "[1]", "{\"ListRooms\":null}", "  \"ListRooms\"  \r\n", "{\"a\":1,\"b\":2}"] {
        s.req(o, "192.168.1.20", g);
    }
    s.req_bytes(o, "192.168.1.20", b"{\"CreateRoom\":{\"room_name\":\"\xff\",\"player_name\":\"x\",\"client_ip_override\":null}}", true);
    s.req_bytes(o, "192.168.1.20", "\"ListRooms\"\u{00A0}".as_bytes(), true);

    o.line("# chat history caps");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "127.0.0.1", &create("Sohbet", "Ali"));
    for k in 0..70 {
        s.req(o, "127.0.0.1", &slot_req("SendChat", "ODA-001", 0, Some("$T0"), &format!(",\"message\":\"mesaj {} {}\"", k, "ğ".repeat(50))));
    }
    s.req(o, "127.0.0.1", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));

    o.line("# rate limits (chat per player, create and join per source)");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create("Hiz", "Ali"));
    for _ in 0..7 {
        s.req(o, "192.168.1.20", &slot_req("SendChat", "ODA-001", 0, Some("$T0"), ",\"message\":\"hey\""));
    }
    for k in 0..7 {
        s.req(o, "192.168.1.77", &create(&format!("R{}", k), "Spam"));
    }
    for _ in 0..17 {
        s.req(o, "192.168.1.88", &join("ODA-404", "J"));
    }

    o.line("# party: local players, launch party, relay virtuals, owner leave, refusals");
    let mut s = Srv::new(o, "192.168.1.5", true);
    s.req(o, "192.168.1.20", &create("Parti", "Ali"));
    s.req(o, "192.168.1.30", &join("ODA-001", "Veli"));
    let lp = |names: &[(&str, &str, Option<u8>)]| -> String {
        let v: Vec<String> = names
            .iter()
            .map(|(n, g, c)| match c {
                Some(c) => format!("{{\"name\":{},\"game_name\":{},\"color\":{}}}", q(n), q(g), c),
                None => format!("{{\"name\":{},\"game_name\":{}}}", q(n), q(g)),
            })
            .collect();
        format!(",\"players\":[{}]", v.join(","))
    };
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), &lp(&[("Kardeş", "", None), ("Arkadaş", "Arkadas Uzun Ad", Some(19))])));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.20", &slot_req("SetLocalPlayers", "ODA-001", 0, Some("$T0"), &lp(&[("A", "a", None), ("B", "b", None), ("C", "c", None), ("D", "d", None), ("E", "e", None), ("F", "f", None)])));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 2, None, ""));
    s.req(o, "192.168.1.40", &join("ODA-001", "Yeni"));
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), &lp(&[("Kardeş", "", None)])));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), &lp(&[])));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), &lp(&[])));
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), &lp(&[("X", "", None), ("Y", "", None)])));
    s.req(o, "192.168.1.30", &slot_req("LeaveRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.20", &slot_req("LeaveRoom", "ODA-001", 3, None, ""));
    o.line("# 3.5 VI-1: leave reasons: a clean leave (MemberLeft) and a lost connection in a match, a leave in the lobby, a prune-free departure list");
    let mut s = Srv::new(o, "192.168.1.5", true);
    s.req(o, "192.168.1.20", &create("Cikis", "Ali"));
    for (i, n) in ["Veli", "Ayse", "Can"].iter().enumerate() {
        s.req(o, &format!("192.168.1.{}", 30 + i), &join("ODA-001", n));
    }
    let lp1 = ",\"players\":[{\"name\":\"Kardes\",\"game_name\":\"\"}]";
    s.req(o, "192.168.1.31", &slot_req("SetLocalPlayers", "ODA-001", 2, Some("$T2"), lp1));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.30", &slot_req("LeaveRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.32", &join("ODA-001", "Gul"));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 0, state: "connected", rtt_ms: 3 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "connected", rtt_ms: 4 });
    // slot 2 leaves on purpose (its virtual player, slot 4, follows), slot 1 (Gul) loses its connection
    s.ev(o, RelayEvent::MemberLeft { room: 1, slot: 2 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    // slot 2 is back (a rejoin): no leave to report any more
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "connected", rtt_ms: 5 });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::MemberLeft { room: 1, slot: 2 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    // more than four departures: only the newest four are listed
    for k in 0..4 {
        s.req(o, "192.168.1.40", &join("ODA-001", &format!("Z{}", k)));
        s.req(o, "192.168.1.40", &slot_req("LeaveRoom", "ODA-001", 5, Some(&format!("$T{}", 5 + k)), ""));
    }
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    o.line("# 3.5 LANSRV-OZET (v3.1 B9): the slow-player marks listed while the match runs, per slot, 1 or 2 only; the newest event wins; another relay room, a room not in a match and the match end change nothing / clear");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create("Yavas", "Ali"));
    for (i, n) in ["Veli", "Ayse", "Can"].iter().enumerate() {
        s.req(o, &format!("192.168.1.{}", 30 + i), &join("ODA-001", n));
    }
    // not in a match yet: ignored
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [0, 1, 0, 0, 0, 0, 0, 0] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    for k in 0..4u8 {
        s.ev(o, RelayEvent::MemberState { room: 1, slot: k, state: "connected", rtt_ms: 3 });
    }
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [0, 0, 1, 0, 0, 0, 0, 0] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 2, marks: [2, 2, 2, 2, 0, 0, 0, 0] });
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [0, 0, 2, 0, 0, 0, 0, 1] });
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [1, 0, 0, 2, 0, 0, 0, 0] });
    s.req(o, "192.168.1.31", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [0; 8] });
    s.req(o, "192.168.1.31", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::SlowMark { room: 1, marks: [0, 1, 0, 0, 0, 0, 0, 0] });
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    o.line("# party off: refused, no V22 fields");
    let mut s = Srv::new(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create("Parti yok", "Ali"));
    s.req(o, "192.168.1.20", &slot_req("SetLocalPlayers", "ODA-001", 0, Some("$T0"), &lp(&[("A", "", None)])));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
}

/// A seeded random session: clients create, join, poll, ready, chat, start, leave, add local players,
/// send wrong or missing tokens and garbage; the relay reports states and match ends.
fn random(o: &mut Out, seed: u64, steps: usize, party: bool) {
    random_with(o, seed, steps, party, false);
}

/// [`random`], with the voice directory written after each request when `voice` (voice_dir.txt).
fn random_with(o: &mut Out, seed: u64, steps: usize, party: bool, voice: bool) {
    if voice {
        o.line(&format!("# random seed {} steps {} party {} voice 1", seed, steps, party as u8));
    } else {
        o.line(&format!("# random seed {} steps {} party {}", seed, steps, party as u8));
    }
    let mut s = Srv::new(o, "192.168.1.5", party);
    if voice {
        s.with_voice(o);
    }
    let mut r = Rng::new(seed);
    // (room id, slot, token index, ip)
    let mut clients: Vec<(String, u8, usize, String)> = Vec::new();
    let mut rooms: Vec<String> = Vec::new();
    let mut chats: std::collections::HashMap<(String, u8), u32> = Default::default();
    let mut ip_uses: std::collections::HashMap<String, u32> = Default::default();
    let mut open_rr: Vec<u32> = Vec::new();
    let mut next_rr = 1u32;
    for _ in 0..steps {
        let op = r.below(100);
        // ruling 324 (3.7 V-YAYIN): the random clients use the three documentation networks (RFC 5737); same draws as before
        let mut ip = format!("{}.{}", ["192.0.2", "198.51.100", "203.0.113"][r.below(3) as usize], 10 + r.below(200));
        if *ip_uses.get(&ip).unwrap_or(&0) >= 4 {
            ip = "127.0.0.1".into();
        }
        let pick = |r: &mut Rng, n: usize| r.below(n as u64) as usize;
        let tokens_before = s.tokens.len();
        if op < 8 || rooms.is_empty() {
            *ip_uses.entry(ip.clone()).or_insert(0) += 1;
            s.req(o, &ip, &create(&format!("Oda {}", r.below(100)), &format!("P{}", r.below(1000))));
            if s.tokens.len() > tokens_before {
                // room ids advance only on a successful create
                let id = format!("ODA-{:03}", rooms.len() + 1);
                rooms.push(id.clone());
                clients.push((id, 0, s.tokens.len() - 1, ip));
            }
        } else if op < 22 {
            *ip_uses.entry(ip.clone()).or_insert(0) += 1;
            let room = if r.chance(0.1) { "ODA-999".to_string() } else { rooms[pick(&mut r, rooms.len())].clone() };
            s.req(o, &ip, &join(&room, &format!("J{}", r.below(1000))));
            if s.tokens.len() > tokens_before {
                // the slot from the response: the lowest free one; read it back from the last resp line
                let last = o.text.lines().rev().find(|l| l.starts_with("resp ")).unwrap().to_string();
                let v: serde_json::Value = serde_json::from_str(&last[5..]).unwrap();
                let slot = v["JoinedRoom"]["assigned_slot"].as_u64().unwrap() as u8;
                clients.push((room, slot, s.tokens.len() - 1, ip));
            }
        } else if clients.is_empty() {
            continue;
        } else if op < 85 {
            let c = clients[pick(&mut r, clients.len())].clone();
            let tok = match r.below(20) {
                0 => None,
                1 => Some("ffff".to_string()),
                2 => Some(format!("$T{}", r.below(s.tokens.len() as u64))),
                _ => Some(format!("$T{}", c.2)),
            };
            let t = tok.as_deref();
            let k = r.below(100);
            let line = if k < 40 {
                slot_req("PollRoom", &c.0, c.1, t, "")
            } else if k < 52 {
                slot_req("SetReady", &c.0, c.1, t, if r.chance(0.5) { ",\"ready\":true" } else { ",\"ready\":false" })
            } else if k < 64 {
                let n = chats.entry((c.0.clone(), c.1)).or_insert(0);
                if *n >= 4 {
                    slot_req("PollRoom", &c.0, c.1, t, "")
                } else {
                    *n += 1;
                    slot_req("SendChat", &c.0, c.1, t, &format!(",\"message\":\"m{}\"", r.below(1000)))
                }
            } else if k < 76 {
                slot_req("StartGame", &c.0, c.1, t, "")
            } else if k < 86 {
                slot_req("LeaveRoom", &c.0, c.1, t, "")
            } else {
                let n = r.below(4) as usize;
                let ps: Vec<String> = (0..n).map(|i| format!("{{\"name\":\"L{}\",\"game_name\":\"\"}}", i)).collect();
                slot_req("SetLocalPlayers", &c.0, c.1, t, &format!(",\"players\":[{}]", ps.join(",")))
            };
            s.req(o, &c.3, &line);
            // a start opens a relay room (the fake relay numbers them 1, 2, ...)
            let opened = o.text.lines().rev().find(|l| !l.starts_with("voice ")).is_some_and(|l| l.starts_with("relay ") && l.contains("open "));
            if opened {
                open_rr.push(next_rr);
                next_rr += 1;
            }
        } else if op < 92 {
            if !open_rr.is_empty() {
                let rr = open_rr[pick(&mut r, open_rr.len())];
                let states = ["connected", "stalled", "gone"];
                s.ev(o, RelayEvent::MemberState { room: rr, slot: r.below(8) as u8, state: states[pick(&mut r, 3)], rtt_ms: r.below(200) as u32 });
            }
        } else if op < 96 {
            if !open_rr.is_empty() {
                let i = pick(&mut r, open_rr.len());
                let rr = open_rr.remove(i);
                s.ev(o, RelayEvent::RoomEmpty(rr));
            }
        } else if op < 98 {
            s.req(o, &ip, "\"ListRooms\"");
        } else {
            s.req(o, &ip, "{\"PollRoom\":{\"room_id\":1}}");
        }
    }
    s.req(o, "127.0.0.1", "\"ListRooms\"");
}

/// voice_dir.txt (voice_vec.rs gen_dir): scripted and random lobby sessions with the voice directory.
pub(crate) fn voice_dir_sessions(o: &mut Out) {
    o.line("# voice directory: create, joins, party virtual players (no voice seat), a leave, a second room, start, the owner leaves, rooms close");
    let mut s = Srv::new(o, "192.168.1.5", true);
    s.with_voice(o);
    s.req(o, "192.168.1.20", &create("Sesli", "Ali"));
    s.req(o, "192.168.1.30", &join("ODA-001", "Veli"));
    s.req(o, "192.168.1.31", &join("ODA-001", "Ayse"));
    let lp2 = ",\"players\":[{\"name\":\"Kardes\",\"game_name\":\"\"},{\"name\":\"Arkadas\",\"game_name\":\"\"}]";
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), lp2));
    s.req(o, "192.168.1.30", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.31", &slot_req("LeaveRoom", "ODA-001", 2, Some("$T2"), ""));
    s.req(o, "192.168.1.40", &join("ODA-001", "Can"));
    s.req(o, "192.168.1.30", &slot_req("SetLocalPlayers", "ODA-001", 1, Some("$T1"), ",\"players\":[]"));
    s.req(o, "192.168.1.50", &create("Ikinci", "Deniz"));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.30", &slot_req("LeaveRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", &slot_req("LeaveRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.40", &slot_req("LeaveRoom", "ODA-001", 2, Some("$T3"), ""));
    s.req(o, "192.168.1.50", &slot_req("LeaveRoom", "ODA-002", 0, Some("$T4"), ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    random_with(o, 31, 300, true, true);
    random_with(o, 32, 300, false, true);
}

pub fn gen() -> Out {
    let mut o = Out::new("lobby", "lobby.rs + lobby_party.rs transcripts (LAN mode), with a fake relay");
    scripted(&mut o);
    random(&mut o, 21, 300, false);
    random(&mut o, 22, 300, true);
    random(&mut o, 23, 450, true);
    o
}

const RJ_WATCH: &str = "8c1e5502a0376bd40011223344556677889900aabbccddeeff00112233445566";
const RJ_OTHER: &str = "0000000000000000000000000000000000000000000000000000000000000001";

fn create_w(name: &str, player: &str, watch: Option<&str>, caps: &str) -> String {
    let w = watch.map_or(String::new(), |w| format!(",\"watch\":{}", q(w)));
    format!("{{\"CreateRoom\":{{\"room_name\":{},\"player_name\":{},\"client_ip_override\":null{}{}}}}}", q(name), q(player), caps, w)
}
fn join_w(room: &str, player: &str, watch: Option<&str>, caps: &str) -> String {
    let w = watch.map_or(String::new(), |w| format!(",\"watch\":{}", q(w)));
    format!("{{\"JoinRoom\":{{\"room_id\":{},\"player_name\":{},\"client_ip_override\":null{}{}}}}}", q(room), q(player), caps, w)
}
fn rejoin_req(room: &str, slot: u8, key: &str, watch: &str) -> String {
    format!(
        "{{\"RejoinRoom\":{{\"room_id\":{},\"slot\":{},\"rejoin_key\":{},\"watch\":{},\"client_build\":\"u3-app-3.5\",\"net_proto\":2}}}}",
        q(room),
        slot,
        q(key),
        q(watch)
    )
}
fn spect_req(kind: &str, room: &str, spect: u8, tok: &str) -> String {
    format!("{{\"{}\":{{\"room_id\":{},\"spect\":{},\"spect_token\":{}}}}}", kind, q(room), spect, q(tok))
}

/// 3.5 LANSRV-PAR (REJOIN-1 / REJOIN-LAN, lobby_spect.rs): a LAN lobby with the match return. Keys at StartGame for a
/// watchable match (the parent's watch and engine), only in each player's own launch; the "rejoin" feature; RejoinRoom's
/// refusals (off, malformed, wrong / stale key, live seat, other build, ended match) and its answers (a returning
/// station's registration with the NEXT key, AddRejoiner), a replaced registration, PollSpectate / LeaveSpectate, a
/// plain SpectateRoom (SPECT_OFF), keys and registrations ending with the match; a host return in a host-migration
/// room; a match whose parent sent no watch (no keys, no feature).
fn rejoin_sessions(o: &mut Out) {
    o.line("# rejoin: a LAN room with the match return (keys, RejoinRoom, the returning station's registration)");
    let mut s = Srv::new_rejoin(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // before a match: no key exists
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "00112233445566778899aabbccddeeff", RJ_WATCH));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    for k in 0..3u8 {
        s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", k, Some(&format!("$T{}", k)), ""));
    }
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    for k in 0..3u8 {
        s.ev(o, RelayEvent::MemberState { room: 1, slot: k, state: "connected", rtt_ms: 2 });
    }
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // slot 1 is live: LIVE_SEAT; wrong key: DENIED; malformed: DENIED; another build: SPECT_BUILD
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH));
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "ffffffffffffffffffffffffffffffff", RJ_WATCH));
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "short", RJ_WATCH));
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_OTHER));
    s.req(o, "192.168.1.21", &rejoin_req("ODA-002", 1, "$R1", RJ_WATCH));
    // the return: a registration with the NEXT key; the old key is spent
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH));
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH));
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 0, state: "bound" });
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "0000"));
    // a second return of the same seat (the next key) replaces the first registration
    s.req(o, "192.168.1.23", &rejoin_req("ODA-001", 1, "$R3", RJ_WATCH));
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "$S1"));
    // slot 2 drops too and returns
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.22", &rejoin_req("ODA-001", 2, "$R2", RJ_WATCH));
    s.req(o, "192.168.1.22", &spect_req("LeaveSpectate", "ODA-001", 1, "nope"));
    s.req(o, "192.168.1.22", &spect_req("LeaveSpectate", "ODA-001", 1, "$S2"));
    s.req(o, "192.168.1.22", &spect_req("LeaveSpectate", "ODA-001", 1, "$S2"));
    s.req(o, "192.168.1.22", &spect_req("PollSpectate", "ODA-001", 1, "$S2"));
    // a plain spectator is never taken on a LAN server
    s.req(o, "192.168.1.30", &format!("{{\"SpectateRoom\":{{\"room_id\":\"ODA-001\",\"player_name\":\"Iz\",\"watch\":{},\"mode\":\"now\"}}}}", q(RJ_WATCH)));
    for k in 0..3u8 {
        s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", k, Some(&format!("$T{}", k)), ""));
    }
    // the match ends: keys and returning stations go
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R4", RJ_WATCH));
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "$S1"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // a match whose parent sent no engine: not watchable, no key, no SetSpect
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.ev(o, RelayEvent::RoomEmpty(2));
    // a room whose owner sent no watch: no feature
    s.req(o, "192.168.1.40", &create_w("Izsiz", "Ece", None, ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");

    o.line("# rejoin hostmig: the host's return in a room with host migration");
    let mut s = Srv::new_rejoin(o, "192.168.1.5", true);
    let caps = ",\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":26700,\"hostmig\":true}";
    s.req(o, "192.168.1.20", &create_w("Host", "Ali", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"interp\""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    // the parent's relay session is gone but no host statue yet: LIVE_SEAT
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 0, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.20", &rejoin_req("ODA-001", 0, "$R0", RJ_WATCH));
    s.ev(o, RelayEvent::HostStatue { room: 1, slot: 0 });
    s.req(o, "192.168.1.20", &rejoin_req("ODA-001", 0, "$R0", RJ_WATCH));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));

    // 3.5 KATIL-35 (relaxes SEC-8B's ruling 191): the host kicks Veli (slot 1) in the running match: kick 1 does not ban, so Veli's
    // return key stays and opens the way back (a Spectating answer); Can (slot 2) dropped without a kick and returns with its key
    o.line("# rejoin kick: a kicked seat (kick 1 or 2, no ban) and a dropped seat can return to the running match");
    let mut s = Srv::new_rejoin(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    for k in 0..3u8 {
        s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", k, Some(&format!("$T{}", k)), ""));
    }
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    for k in 0..3u8 {
        s.ev(o, RelayEvent::MemberState { room: 1, slot: k, state: "connected", rtt_ms: 2 });
    }
    s.req(o, "192.168.1.20", "{\"KickPlayer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"target\":1}}");
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH));
    s.req(o, "192.168.1.22", &rejoin_req("ODA-001", 2, "$R2", RJ_WATCH));

    // 3.5 KATIL-35: the THIRD kick of Veli's address (kicks 1 and 2 in the lobby, he joins again each time; the third in the running match) is
    // the ban kick: his return key goes with it (REJOIN_ENDED), Can (slot 2) dropped without a kick and still returns
    o.line("# rejoin kick ban: the ban kick (the 3rd of an address) drops the seat's return key; a dropped seat keeps its key");
    let mut s = Srv::new_rejoin(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create_w("Ban", "Ali", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), ""));
    for _ in 0..2 {
        s.req(o, "192.168.1.20", "{\"KickPlayer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"target\":1}}");
        s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    }
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T4"), ""));
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    for k in 0..3u8 {
        s.ev(o, RelayEvent::MemberState { room: 1, slot: k, state: "connected", rtt_ms: 2 });
    }
    s.req(o, "192.168.1.20", "{\"KickPlayer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"target\":1}}");
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 2, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH));
    s.req(o, "192.168.1.22", &rejoin_req("ODA-001", 2, "$R2", RJ_WATCH));

    // 3.6 KATIL-1: a seat the host kicked in the running match that came back ("Oyuna dön") is listed in the room's players again; the
    // host kicks it again (its registration goes, its token is told KICKED, the next key still opens a return); the third kick of the
    // address is the ban kick (KICK_BANNED on its token, REJOIN_ENDED on the key, KICK_BANNED on a join)
    o.line("# rejoin kick again: a returned kicked seat is listed, kicked again (KICKED), returns, the 3rd kick bans (KICK_BANNED)");
    let mut s = Srv::new_rejoin(o, "192.168.1.5", false);
    s.req(o, "192.168.1.20", &create_w("Tekrar", "Ali", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    for k in 0..3u8 {
        s.ev(o, RelayEvent::MemberState { room: 1, slot: k, state: "connected", rtt_ms: 2 });
    }
    let kick = "{\"KickPlayer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"target\":1}}";
    s.req(o, "192.168.1.20", kick); // kick 1: Veli is a lobby member
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R1", RJ_WATCH)); // "Oyuna dön": a returning station, no lobby seat
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), "")); // the room lists Veli again
    s.req(o, "192.168.1.20", kick); // kick 2: the returning station
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "$S0")); // KICKED
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), "")); // gone from the list
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R3", RJ_WATCH)); // the next key returns again
    s.req(o, "192.168.1.20", kick); // kick 3: the ban kick
    s.req(o, "192.168.1.21", &spect_req("PollSpectate", "ODA-001", 0, "$S1")); // KICK_BANNED
    s.req(o, "192.168.1.21", &rejoin_req("ODA-001", 1, "$R4", RJ_WATCH)); // REJOIN_ENDED
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), "")); // KICK_BANNED
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    // the same kick of a seat that is neither a member nor a returning station
    s.req(o, "192.168.1.20", kick);
}

/// 3.5 LANSRV-PAR: lobby_rejoin.txt (the format of lobby.txt; `cfg <ip> 0 rejoin <hostmig>` = a LAN lobby with the
/// match return; `$R<k>` / `$S<k>` = the k-th return key / spectator token issued).
pub fn gen_rejoin() -> Out {
    let mut o = Out::new("lobby_rejoin", "lobby.rs + lobby_spect.rs transcripts of a LAN lobby with the match return (REJOIN-LAN)");
    rejoin_sessions(&mut o);
    o
}

// ------------------------------------------------------------------ 3.5 BOT-2: BOT-1's takeover in a LAN lobby

fn take_req(room: &str, player: &str, watch: &str) -> String {
    format!(
        "{{\"SpectateRoom\":{{\"room_id\":{},\"player_name\":{},\"client_build\":\"u3-app-3.5\",\"net_proto\":2,\"watch\":{},\"mode\":\"take\"}}}}",
        q(room),
        q(player),
        q(watch)
    )
}

/// BOT-1 (lobby_spect.rs take_room, take_poll, take_ok, com_free, takers, spect_event "takenN"; lobby.rs set_take) in a
/// LAN lobby: the seats' `take`, the parent's `com` (a client's ignored, malformed values ignored), the "takeover"
/// feature with `com_seats`, every refusal of `SpectateRoom mode "take"` (TAKE_OFF: server off, a player without
/// `take`, no match, host statue; SPECT_BAD, SPECT_NOT_FOUND, SPECT_BUILD, TAKE_NONE), the newcomer's registration
/// (AddRejoiner with TAKE_AID, Spectating with its ticket, no `rejoin`), PollSpectate / LeaveSpectate, the room's
/// `takers` (waiting, then the seat), the match end taking the newcomers and the report away.
fn take_sessions(o: &mut Out) {
    const TK: &str = ",\"take\":true";
    o.line("# take off: a LAN lobby with the match return but without --takeover");
    let mut s = Srv::new_take(o, "192.168.1.5", false, false);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":252"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_WATCH));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));

    o.line("# take: every player's app has take; the parent reports its computer seats");
    let mut s = Srv::new_take(o, "192.168.1.5", false, true);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    // Veli's app first without take (false and a non-bool read as absent), then the room cannot take newcomers
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ",\"take\":false"));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), ",\"take\":1"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // no match yet: TAKE_OFF
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_WATCH));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":248"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_WATCH));
    s.ev(o, RelayEvent::RoomEmpty(1));
    // Veli and Can leave and come back with take
    s.req(o, "192.168.1.21", &slot_req("LeaveRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.22", &slot_req("LeaveRoom", "ODA-001", 2, Some("$T2"), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":248"));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"interp\""));
    s.ev(o, RelayEvent::SeatMap { room: 2, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    // the room offers takeover only once the parent reported its computer seats; a client's report and bad values count not
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T3"), ",\"com\":248"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":249"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":256"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":\"x\""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":248,\"ping_ms\":12"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // refusals: a malformed watch, an unknown room, another build
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", "short"));
    s.req(o, "192.168.1.30", &take_req("ODA-009", "Yeni", RJ_WATCH));
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_OTHER));
    // the newcomer: a registration with its ticket at once (AddRejoiner TAKE_AID); the list holds one seat for it
    s.req(o, "192.168.1.31", &take_req("ODA-001", "  [Yeni ", RJ_WATCH));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T3"), ""));
    s.ev(o, RelayEvent::SpectState { room: 2, spect: 0, state: "bound" });
    s.req(o, "192.168.1.31", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
    // a second newcomer (no name), a third one
    s.req(o, "192.168.1.32", &take_req("ODA-001", "", RJ_WATCH));
    s.req(o, "192.168.1.33", &take_req("ODA-001", "Uc", RJ_WATCH));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // the relay names seat 3 for the first newcomer (its round start); a "taken" of a plain index is ignored
    s.ev(o, RelayEvent::SpectState { room: 2, spect: 0, state: "taken3" });
    s.ev(o, RelayEvent::SpectState { room: 2, spect: 5, state: "taken4" });
    // 3.6 A-YERINE-GEC (H-120): the relay's round trip of the first newcomer's session goes into its entry; a plain index's
    // and another room's are ignored
    s.ev(o, RelayEvent::SpectRtt { room: 2, spect: 0, rtt_ms: 37 });
    s.ev(o, RelayEvent::SpectRtt { room: 2, spect: 5, rtt_ms: 99 });
    s.ev(o, RelayEvent::SpectRtt { room: 9, spect: 0, rtt_ms: 88 });
    // 3.6 A-YERINE-GEC (H-119): the newcomer without a name takes seat 5 and is "Bomber6" from then on
    s.ev(o, RelayEvent::SpectState { room: 2, spect: 1, state: "taken5" });
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T4"), ""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":240"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // the second newcomer leaves; the parent reports no computer seat: TAKE_NONE, no feature
    s.req(o, "192.168.1.32", &spect_req("LeaveSpectate", "ODA-001", 1, "$S1"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":0"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.34", &take_req("ODA-001", "Dort", RJ_WATCH));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":224"));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T3"), ""));
    // the match ends: newcomers, their seats and the report go
    s.ev(o, RelayEvent::RoomEmpty(2));
    s.req(o, "192.168.1.31", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T3"), ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.35", &take_req("ODA-001", "Bes", RJ_WATCH));

    o.line("# take hostmig: a host statue takes no newcomer");
    let mut s = Srv::new_take(o, "192.168.1.5", true, true);
    let caps = ",\"caps\":{\"parent\":true,\"lan_server\":true,\"lan_port\":26700,\"hostmig\":true},\"take\":true";
    s.req(o, "192.168.1.20", &create_w("Host", "Ali", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), caps));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"interp\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":248"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_WATCH));
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 0, state: "gone", rtt_ms: 0 });
    s.ev(o, RelayEvent::HostStatue { room: 1, slot: 0 });
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.21", "\"ListRooms\"");
    s.req(o, "192.168.1.31", &take_req("ODA-001", "Iki", RJ_WATCH));
    // after the statue the new owner's report does not count (the match parent is still the statue's slot)
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ",\"com\":248"));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));

    o.line("# 3.7 X-GIRIS (H-125): the running match's session opens without a member (left_out: its slot, the seats free now)");
    let mut s = Srv::new_take(o, "192.168.1.5", false, true);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.22", &join_w("ODA-001", "Can", Some(RJ_WATCH), TK));
    // an event outside a match changes nothing
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 3 });
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 2, 255, 255, 255, 255, 255] });
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 3 });
    // no seat reported yet: the slot alone; then the parent's empty seats
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":0,\"free\":252"));
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    // the left-out member takes one of them with its lobby seat kept; a member that drops out later stays "in"
    s.req(o, "192.168.1.22", &take_req("ODA-001", "Can", RJ_WATCH));
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 1 });
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    // everybody in (a late one came): no field; the session closes: no field
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 7 });
    s.req(o, "192.168.1.22", &slot_req("PollRoom", "ODA-001", 2, Some("$T2"), ""));
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 0 });
    s.ev(o, RelayEvent::DsSlots { room: 1, slots: 5 });
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
}

/// 3.5 GEC-1 (`docs/v35/GEC-1.md`): the parent's `free` (empty seats) beside `com` in a LAN lobby: `free_seats` in the
/// room list only while one is left, `com_seats` = the computer seats left after the empty ones, waiting newcomers hold
/// empty seats first, a room with empty seats only is takeable, a client's / a malformed `free` counts not, `free` 0 and
/// a parent that never sends it = BOT-1's lines, TAKE_NONE when no seat of either kind is left, the match end.
fn take_free_sessions(o: &mut Out) {
    const TK: &str = ",\"take\":true";
    o.line("# take free: two players, the parent reports computer seats 2, 3 and empty seats 4..7");
    let mut s = Srv::new_take(o, "192.168.1.5", false, true);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 255, 255, 255, 255, 255, 255] });
    // BOT-1's report alone, then free 0: the same line
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":0"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // a client's free and malformed values count not
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ",\"free\":240"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":241"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":256"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":\"x\""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":240,\"ping_ms\":9"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // three newcomers wait: they hold three empty seats
    s.req(o, "192.168.1.31", &take_req("ODA-001", "Bir", RJ_WATCH));
    s.req(o, "192.168.1.32", &take_req("ODA-001", "Iki", RJ_WATCH));
    s.req(o, "192.168.1.33", &take_req("ODA-001", "Uc", RJ_WATCH));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // the relay names seats 4, 5, 6; the parent then reports 7 empty
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 0, state: "taken4" });
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 1, state: "taken5" });
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 2, state: "taken6" });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":128"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    // two more: the empty seat, then a computer seat
    s.req(o, "192.168.1.34", &take_req("ODA-001", "Dort", RJ_WATCH));
    s.req(o, "192.168.1.35", &take_req("ODA-001", "Bes", RJ_WATCH));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // they leave; empty seats only: still takeable
    s.req(o, "192.168.1.34", &spect_req("LeaveSpectate", "ODA-001", 3, "$S3"));
    s.req(o, "192.168.1.35", &spect_req("LeaveSpectate", "ODA-001", 4, "$S4"));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":0,\"free\":128"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // nothing left: no feature, TAKE_NONE
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":0,\"free\":0"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.36", &take_req("ODA-001", "Alti", RJ_WATCH));
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", "\"ListRooms\"");

    o.line("# take free off: without --takeover the parent's free is ignored");
    let mut s = Srv::new_take(o, "192.168.1.5", false, false);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":12,\"free\":240"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.30", &take_req("ODA-001", "Yeni", RJ_WATCH));
}

/// 3.5 GEC-1: lobby_take_free.txt (the format of lobby_take.txt).
pub fn gen_take_free() -> Out {
    let mut o = Out::new("lobby_take_free", "lobby.rs + lobby_spect.rs transcripts of a LAN lobby with GEC-1's empty seats");
    take_free_sessions(&mut o);
    o
}

/// 3.5 BOT-2: lobby_take.txt (the format of lobby_rejoin.txt; `cfg <ip> 0 take <hostmig> <takeover>` = a LAN lobby
/// with the match return and, when 1, BOT-1's takeover).
pub fn gen_take() -> Out {
    let mut o = Out::new("lobby_take", "lobby.rs + lobby_spect.rs transcripts of a LAN lobby with BOT-1's takeover");
    take_sessions(&mut o);
    o
}

/// 3.5 SEC-8: lobby_private.txt (the format of lobby_take.txt; `cfg <ip> 0 private` = a LAN lobby with request extensions). Private
/// rooms, the code check, the throttle, the hidden list entry, the kick and the kicked app's answers; the join codes are `$C<k>`.
fn private_sessions(o: &mut Out) {
    fn create_p(name: &str, player: &str, private: bool) -> String {
        format!("{{\"CreateRoom\":{{\"room_name\":{},\"player_name\":{},\"client_ip_override\":null{}}}}}", q(name), q(player), if private { ",\"private\":true" } else { "" })
    }
    fn join_c(room: &str, player: &str, code: Option<&str>) -> String {
        let c = code.map(|c| format!(",\"code\":{}", q(c))).unwrap_or_default();
        format!("{{\"JoinRoom\":{{\"room_id\":{},\"player_name\":{},\"client_ip_override\":null{}}}}}", q(room), q(player), c)
    }
    fn kick(room: &str, slot: u8, tok: &str, target: u8) -> String {
        format!("{{\"KickPlayer\":{{\"room_id\":{},\"slot\":{},\"player_token\":{},\"target\":{}}}}}", q(room), slot, q(tok), target)
    }
    fn spect_c(room: &str, mode: &str, code: Option<&str>) -> String {
        let c = code.map(|c| format!(",\"code\":{}", q(c))).unwrap_or_default();
        format!("{{\"SpectateRoom\":{{\"room_id\":{},\"player_name\":\"Izle\",\"client_build\":null,\"net_proto\":null,\"watch\":{},\"mode\":{}{}}}}}", q(room), q(RJ_WATCH), q(mode), c)
    }
    o.line("# private: a LAN lobby; Ali makes a private room, Ayse a public one");
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".to_string());
    cfg.party = false;
    cfg.hostmig = false;
    let (tx, log) = relay_thread();
    o.line("cfg 192.168.1.5 0 private");
    let mut s = Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: true, voice: None };
    s.req(o, "192.168.1.20", &create_p("Gizli Cuma", "Ali", true));
    s.req(o, "192.168.1.25", &create_p("Acik Oda", "Ayse", false));
    s.req(o, "192.168.1.21", "\"ListRooms\"");
    // no code, a wrong one, the right one typed loosely; a code sent to a public room is ignored
    s.req(o, "192.168.1.21", &join_c("ODA-001", "Veli", None));
    s.req(o, "192.168.1.21", &join_c("ODA-001", "Veli", Some("ZZZZZZ")));
    s.req(o, "192.168.1.21", &join_c("ODA-001", "Veli", Some("$L0")));
    s.req(o, "192.168.1.26", &join_c("ODA-002", "Can", Some("$C0")));
    // the host's own polls carry the code, a guest's do not
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T2"), ""));
    s.req(o, "192.168.1.21", "\"ListRooms\"");
    // spectating needs the code (a LAN room has no plain spectators: SPECT_OFF after the code)
    s.req(o, "192.168.1.30", &spect_c("ODA-001", "next", None));
    s.req(o, "192.168.1.30", &spect_c("ODA-001", "now", Some("WRONG2")));
    s.req(o, "192.168.1.30", &spect_c("ODA-001", "now", Some("$C0")));
    // five wrong codes from one address, then even the right one is refused unread; another address is not
    for c in ["AAAAAA", "BBBBBB", "CCCCCC", "DDDDDD", "EEEEEE"] {
        s.req(o, "192.168.1.22", &join_c("ODA-001", "Can", Some(c)));
    }
    s.req(o, "192.168.1.22", &join_c("ODA-001", "Can", Some("$C0")));
    s.req(o, "192.168.1.22", &join_c("ODA-001", "Can", Some("FFFFFF")));
    s.req(o, "192.168.1.23", &join_c("ODA-001", "Can", Some("$C0")));
    // the kick: a guest cannot, the host cannot kick itself or an empty seat, then kicks Veli (slot 1)
    s.req(o, "192.168.1.21", &kick("ODA-001", 1, "$T2", 2));
    s.req(o, "192.168.1.20", &kick("ODA-001", 0, "$T0", 0));
    s.req(o, "192.168.1.20", &kick("ODA-001", 0, "$T0", 6));
    s.req(o, "192.168.1.20", &kick("ODA-001", 0, "$T0", 1));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T2"), ""));
    s.req(o, "192.168.1.21", &slot_req("SendChat", "ODA-001", 1, Some("$T2"), ",\"message\":\"hi\""));
    s.req(o, "192.168.1.21", &slot_req("LeaveRoom", "ODA-001", 1, Some("$T2"), ""));
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ""));
    // a stranger with a wrong token is just unauthorised
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("00000000000000000000000000000000"), ""));
    // a kick in a running match: the seat leaves the lobby, the match goes on
    s.req(o, "192.168.1.27", &join_c("ODA-001", "Dan", Some("$C0")));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.20", &kick("ODA-001", 0, "$T0", 1));
    s.req(o, "192.168.1.27", &slot_req("PollRoom", "ODA-001", 1, Some("$T5"), ""));
    s.req(o, "192.168.1.21", "\"ListRooms\"");
    // the host leaves a private room: the next host sees the code
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &slot_req("LeaveRoom", "ODA-001", 0, Some("$T0"), ""));
    s.req(o, "192.168.1.23", &slot_req("PollRoom", "ODA-001", 2, Some("$T4"), ""));
    s.req(o, "192.168.1.24", &join_c("ODA-002", "Ece", None));
    s.req(o, "192.168.1.25", &kick("ODA-002", 0, "$T1", 1));
    s.req(o, "192.168.1.25", "\"ListRooms\"");

    // 3.5 ODA-AT (ruling 254): a fresh LAN lobby; Oya's room counts Veli's kicks: after the 1st and the 2nd he joins again at once,
    // the 3rd bans his address from that room (his own requests and every later join or computer-seat take: KICK_BANNED). Another
    // address joins; Veli joins another room of the same server.
    o.line("# kick count: kicks 1 and 2 let the address back in, the 3rd bans it from that room only");
    let mut cfg = LobbyConfig::new(mode::LAN, "192.168.1.5".to_string());
    cfg.party = false;
    cfg.hostmig = false;
    let (tx, log) = relay_thread();
    o.line("cfg 192.168.1.5 0 private");
    let mut s = Srv { lobby: Lobby::new(cfg, Some(tx.clone())), tx, log, tokens: Vec::new(), keys: Vec::new(), stoks: Vec::new(), vkeys: Vec::new(), codes: Vec::new(), ext: true, voice: None };
    s.req(o, "192.168.1.40", &create_p("Uc Hak", "Oya", false));
    for t in ["$T1", "$T2", "$T3"] {
        s.req(o, "192.168.1.41", &join_c("ODA-001", "Veli", None));
        s.req(o, "192.168.1.40", &kick("ODA-001", 0, "$T0", 1));
        s.req(o, "192.168.1.41", &slot_req("PollRoom", "ODA-001", 1, Some(t), ""));
        s.req(o, "192.168.1.41", &slot_req("LeaveRoom", "ODA-001", 1, Some(t), ""));
    }
    s.req(o, "192.168.1.41", &join_c("ODA-001", "Veli", None));
    s.req(o, "192.168.1.41", &spect_c("ODA-001", "take", None));
    s.req(o, "192.168.1.42", &join_c("ODA-001", "Can", None));
    s.req(o, "192.168.1.43", &create_p("Diger", "Dan", false));
    s.req(o, "192.168.1.41", &join_c("ODA-002", "Veli", None));
    s.req(o, "192.168.1.41", "\"ListRooms\"");
}

/// 3.5 SEC-8: lobby_private.txt.
pub fn gen_private() -> Out {
    let mut o = Out::new("lobby_private", "lobby.rs + lobby_private.rs transcripts of a LAN lobby with SEC-8's private rooms and the kick");
    private_sessions(&mut o);
    o
}

// ------------------------------------------------------------------ 3.6 DURUM-LANSRV: the round-start state in a LAN lobby

fn seed_take(room: &str, player: &str, watch: &str, seed: &str) -> String {
    format!(
        "{{\"SpectateRoom\":{{\"room_id\":{},\"player_name\":{},\"client_build\":\"u3-app-3.6\",\"net_proto\":2,\"watch\":{},\"mode\":\"take\"{}}}}}",
        q(room),
        q(player),
        q(watch),
        seed
    )
}

fn seed_host_req(room: &str, slot: u8, tok: &str, watch: &str) -> String {
    format!("{{\"SeedHost\":{{\"room_id\":{},\"slot\":{},\"player_token\":{},\"watch\":{}}}}}", q(room), slot, q(tok), q(watch))
}

fn seed_poll_req(room: &str, slot: u8, tok: &str) -> String {
    format!("{{\"SeedPoll\":{{\"room_id\":{},\"slot\":{},\"player_token\":{}}}}}", q(room), slot, q(tok))
}

fn join_answer_req(room: &str, slot: u8, tok: &str, spect: u8, accept: bool) -> String {
    format!(
        "{{\"JoinAnswer\":{{\"room_id\":{},\"slot\":{},\"player_token\":{},\"spect\":{},\"accept\":{}}}}}",
        q(room),
        slot,
        q(tok),
        spect,
        accept
    )
}

/// lobby_seed.rs in a LAN lobby (the cases of net/blt2-net/tests/seed_lobby.rs): SeedHost only from the running match's
/// parent with its token and the match's watch (SEED_NOT_PARENT, unauthorized, SPECT_BUILD); a `seed` take before the
/// uploader exists is SEED_NO_HOST (nothing registered); the uploader is no spectator (the view's count, the room list's
/// feature "seed"); the asked newcomer (AddRejoiner TAKE_AID + SeedRole 2), a plain take (no role); SeedPoll; JoinAnswer
/// from the parent only, once (SEED_NOT_ASKED); the relay's seed_* words; a newer SeedHost replaces the older one; a
/// returning player's `seed` RejoinRoom is OWN, granted, `ret`, never asked; malformed seed requests; the match end
/// takes the uploader away. Then the same lobby with seed off: SEED_OFF everywhere, the `seed` field ignored.
fn seed_sessions(o: &mut Out) {
    const TK: &str = ",\"take\":true";
    const SD: &str = ",\"seed\":true";
    o.line("# seed on: a LAN lobby with the match return, the takeover and the round-start state");
    let mut s = Srv::new_seed(o, "192.168.1.5", false, true);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    // no match yet: the parent cannot register
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_WATCH));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 255, 255, 255, 255, 255, 255] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":252"));
    // a newcomer cannot ask before the parent registered its uploader (nothing registered)
    s.req(o, "192.168.1.30", &seed_take("ODA-001", "Yeni", RJ_WATCH, SD));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // not the parent, a wrong token, another watch, a malformed watch, an unknown room
    s.req(o, "192.168.1.21", &seed_host_req("ODA-001", 1, "$T1", RJ_WATCH));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T1", RJ_WATCH));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_OTHER));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", "short"));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-009", 0, "$T0", RJ_WATCH));
    // malformed seed requests (a missing field, a wrong type): not requests
    s.req(o, "192.168.1.20", "{\"SeedHost\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\"}}");
    s.req(o, "192.168.1.20", "{\"JoinAnswer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"spect\":1,\"accept\":1}}");
    s.req(o, "192.168.1.20", "{\"SeedPoll\":{\"room_id\":\"ODA-001\",\"slot\":256,\"player_token\":\"$T0\"}}");
    // the uploader: Spectating with its ticket, not counted
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_WATCH));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    // the newcomer asks; a plain take stays BOT-1's (no role); a seed field that is not true is absent
    s.req(o, "192.168.1.30", &seed_take("ODA-001", "Yeni", RJ_WATCH, SD));
    s.req(o, "192.168.1.31", &seed_take("ODA-001", "Eski", RJ_WATCH, ""));
    s.req(o, "192.168.1.32", &seed_take("ODA-001", "Uc", RJ_WATCH, ",\"seed\":1"));
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    s.req(o, "192.168.1.21", &seed_poll_req("ODA-001", 1, "$T1"));
    // only the parent answers; once; a plain newcomer was never asked
    s.req(o, "192.168.1.21", &join_answer_req("ODA-001", 1, "$T1", 1, true));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 1, true));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 1, false));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 2, true));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 7, true));
    // the relay's words (and an unknown one = cancel); a seed word for a plain index changes nothing visible
    for st in ["seed_granted", "seed_sent", "seed_ready", "seed_done", "seed_missed", "seed_failed", "seed_refused", "seed_zzz"] {
        s.ev(o, RelayEvent::SpectState { room: 1, spect: 1, state: st });
        s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    }
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 2, state: "seed_sent" });
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 1, state: "bound" });
    s.req(o, "192.168.1.30", &spect_req("PollSpectate", "ODA-001", 1, "$S1"));
    // the uploader keeps its registration alive with PollSpectate; a newer SeedHost replaces it
    s.req(o, "192.168.1.20", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_WATCH));
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    // a second asked newcomer, refused
    s.req(o, "192.168.1.33", &seed_take("ODA-001", "Dort", RJ_WATCH, SD));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 4, false));
    // Veli's seat drops; his return with `seed` is OWN (granted, ret), never asked
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.ev(o, RelayEvent::MemberState { room: 1, slot: 1, state: "gone", rtt_ms: 0 });
    s.req(o, "192.168.1.21", &rejoin_req_seed("ODA-001", 1, "$R1", RJ_WATCH));
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 5, false));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // the uploader leaves (LeaveSpectate): no "seed" feature, a new seed take is SEED_NO_HOST
    s.req(o, "192.168.1.20", &spect_req("LeaveSpectate", "ODA-001", 0, "$S4"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.req(o, "192.168.1.34", &seed_take("ODA-001", "Bes", RJ_WATCH, SD));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_WATCH));
    // the match ends: the uploader registration goes with it
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    s.req(o, "192.168.1.20", "\"ListRooms\"");

    o.line("# seed off: the new requests answer SEED_OFF, the seed field is ignored (BOT-1's take as before, no role)");
    let mut s = Srv::new_seed(o, "192.168.1.5", false, false);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), TK));
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"interp\""));
    s.ev(o, RelayEvent::SeatMap { room: 1, aids: [0, 1, 255, 255, 255, 255, 255, 255] });
    s.req(o, "192.168.1.20", &slot_req("PollRoom", "ODA-001", 0, Some("$T0"), ",\"com\":252"));
    s.req(o, "192.168.1.20", &seed_host_req("ODA-001", 0, "$T0", RJ_WATCH));
    s.req(o, "192.168.1.20", &seed_poll_req("ODA-001", 0, "$T0"));
    s.req(o, "192.168.1.20", &join_answer_req("ODA-001", 0, "$T0", 0, true));
    s.req(o, "192.168.1.30", &seed_take("ODA-001", "Yeni", RJ_WATCH, SD));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    s.ev(o, RelayEvent::SpectState { room: 1, spect: 0, state: "seed_granted" });
    s.req(o, "192.168.1.30", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
}

fn rejoin_req_seed(room: &str, slot: u8, key: &str, watch: &str) -> String {
    format!(
        "{{\"RejoinRoom\":{{\"room_id\":{},\"slot\":{},\"rejoin_key\":{},\"watch\":{},\"net_proto\":2,\"seed\":true}}}}",
        q(room),
        slot,
        q(key),
        q(watch)
    )
}

/// 3.6 DURUM-LANSRV: lobby_seed_lan.txt (the format of lobby_take.txt; `cfg <ip> 0 seed <hostmig> <seed>` = a LAN lobby
/// with the match return, the takeover and, when 1, the round-start state).
pub fn gen_seed() -> Out {
    let mut o = Out::new("lobby_seed_lan", "lobby.rs + lobby_spect.rs + lobby_seed.rs transcripts of a LAN lobby with the round-start state (DURUM-ROLE)");
    seed_sessions(&mut o);
    o
}

// ------------------------------------------------------------------ 3.7 P-LANCAST (lobby_cast.rs CastHost)

fn cast_host_req(room: &str, slot: u8, tok: &str, watch: &str, on: bool) -> String {
    format!("{{\"CastHost\":{{\"room_id\":{},\"slot\":{},\"player_token\":{},\"watch\":{},\"on\":{}}}}}", q(room), slot, q(tok), q(watch), on)
}

fn cast_sessions(o: &mut Out) {
    o.line("# cast: the room owner turns the internet cast on and off (a LAN lobby with the match return = the set store)");
    let mut s = Srv::new_seed(o, "192.168.1.5", false, true);
    s.req(o, "192.168.1.20", &create_w("Cuma", "Ali", Some(RJ_WATCH), ""));
    s.req(o, "192.168.1.21", &join_w("ODA-001", "Veli", Some(RJ_WATCH), ""));
    // not the owner, a wrong token, a malformed watch, an unknown room
    s.req(o, "192.168.1.21", &cast_host_req("ODA-001", 1, "$T1", RJ_WATCH, true));
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T1", RJ_WATCH, true));
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T0", "short", true));
    s.req(o, "192.168.1.20", &cast_host_req("ODA-009", 0, "$T0", RJ_WATCH, true));
    // malformed (no `on`, `on` not a bool): not requests
    s.req(o, "192.168.1.20", "{\"CastHost\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"watch\":\"x\"}}");
    s.req(o, "192.168.1.20", "{\"CastHost\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"$T0\",\"watch\":\"x\",\"on\":1}}");
    // a dedicated server's requests: CAST_OFF here
    s.req(o, "192.168.1.20", "{\"CastOpen\":{\"room_name\":\"a\",\"host_name\":\"b\",\"players\":[],\"watch\":\"x\",\"engine\":\"interp\"}}");
    s.req(o, "192.168.1.20", "\"ListCasts\"");
    // on: the owner's cast registration (not counted), every member sees `cast`
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T0", RJ_WATCH, true));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", "\"ListRooms\"");
    // the match: the registration gets its ticket
    s.req(o, "192.168.1.20", &slot_req("StartGame", "ODA-001", 0, Some("$T0"), ",\"engine\":\"jit-a64\""));
    s.req(o, "192.168.1.20", &spect_req("PollSpectate", "ODA-001", 0, "$S0"));
    // a newer CastHost replaces it (a ticket at once: the match runs)
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T0", RJ_WATCH, true));
    s.req(o, "192.168.1.20", &spect_req("PollSpectate", "ODA-001", 0, "$S1"));
    // the match ends: the registration stays and waits
    s.ev(o, RelayEvent::RoomEmpty(1));
    s.req(o, "192.168.1.20", &spect_req("PollSpectate", "ODA-001", 0, "$S1"));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    // off: gone, the badge too
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T0", RJ_WATCH, false));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
    s.req(o, "192.168.1.20", &spect_req("PollSpectate", "ODA-001", 0, "$S1"));
    // on again, then its LeaveSpectate ends it as well
    s.req(o, "192.168.1.20", &cast_host_req("ODA-001", 0, "$T0", RJ_WATCH, true));
    s.req(o, "192.168.1.20", &spect_req("LeaveSpectate", "ODA-001", 0, "$S2"));
    s.req(o, "192.168.1.21", &slot_req("PollRoom", "ODA-001", 1, Some("$T1"), ""));
}

/// 3.7 P-LANCAST: lobby_cast_lan.txt (the format of lobby_seed_lan.txt).
pub fn gen_cast() -> Out {
    let mut o = Out::new("lobby_cast_lan", "lobby.rs + lobby_spect.rs + lobby_cast.rs transcripts of a LAN lobby whose owner casts its matches (P-LANCAST)");
    cast_sessions(&mut o);
    o
}
