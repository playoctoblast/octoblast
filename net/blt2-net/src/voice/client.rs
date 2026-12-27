//! Reference voice client (sans-IO): what the C++ client (`app20/voice/`)
//! mirrors. Used by the tests and by the `voiceload` example (server CPU
//! per voice stream).

use super::*;

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ClientEvent {
    Welcome(Welcome),
    Reject(u8),
    Frame { from: u8, frame: Frame },
    Pong { nonce: u32, members: u8, talking: u8 },
    Bye(u8),
}

pub struct VoiceClient {
    pub room_id: String,
    pub slot: u8,
    pub session_id: u64,
    pub client_time_ms: u64,
    keys: Keys,
    tx_seq: u32,
    rx: ReplayWindow,
    pub welcomed: bool,
}

impl VoiceClient {
    pub fn new(token: &str, room_id: &str, slot: u8, session_id: u64, client_time_ms: u64) -> Self {
        VoiceClient {
            room_id: room_id.to_string(),
            slot,
            session_id,
            client_time_ms,
            keys: keys(token, room_id, slot, session_id),
            tx_seq: 0,
            rx: ReplayWindow::default(),
            welcomed: false,
        }
    }

    fn next(&mut self, kind_: u8, body: &[u8]) -> Vec<u8> {
        if self.tx_seq == u32::MAX {
            return Vec::new(); // SEC-3: never wrap (a repeated nonce); a new session makes new keys
        }
        self.tx_seq += 1;
        seal(kind_, self.session_id, self.tx_seq, body, &self.keys.c2s)
    }

    pub fn hello(&mut self, _now_us: u64) -> Vec<u8> {
        let h = Hello { room_id: self.room_id.clone(), slot: self.slot, client_time_ms: self.client_time_ms, proto: PROTO };
        self.next(kind::HELLO, &h.encode())
    }

    pub fn frame(&mut self, now_us: u64, frame_seq: u32, flags: u8, level: u8, opus: &[u8]) -> Vec<u8> {
        let f = Frame { frame_seq, flags, level, t_send_us: now_us as u32, opus: opus.to_vec() };
        self.next(kind::FRAME, &f.encode())
    }

    pub fn ping(&mut self, nonce: u32, talking: bool) -> Vec<u8> {
        self.next(kind::PING, &ping_body(nonce, talking))
    }

    pub fn bye(&mut self) -> Vec<u8> {
        self.next(kind::BYE, &code_body(bye::QUIT))
    }

    /// An authenticated server datagram of this session, decoded; None for
    /// anything else (other sessions, forgeries, replays, bad bodies).
    pub fn on_datagram(&mut self, d: &[u8]) -> Option<ClientEvent> {
        let h = parse_header(d)?;
        if h.session_id != self.session_id || !self.rx.check(h.seq) {
            return None;
        }
        let plain = open(d, &self.keys.s2c)?;
        self.rx.commit(h.seq);
        let b = body(&plain);
        match h.kind {
            kind::WELCOME => {
                let w = Welcome::decode(b)?;
                self.welcomed = true;
                Some(ClientEvent::Welcome(w))
            }
            kind::REJECT => Some(ClientEvent::Reject(decode_code(b)?)),
            kind::FRAME_FWD => {
                let (from, frame) = decode_fwd(b)?;
                Some(ClientEvent::Frame { from, frame })
            }
            kind::PONG => {
                let (nonce, members, talking) = decode_pong(b)?;
                Some(ClientEvent::Pong { nonce, members, talking })
            }
            kind::BYE => {
                self.welcomed = false;
                Some(ClientEvent::Bye(decode_code(b)?))
            }
            _ => None,
        }
    }
}
