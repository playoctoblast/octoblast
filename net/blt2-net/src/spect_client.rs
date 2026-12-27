//! SEY-5: a synthetic spectator (the relay side's reference endpoint, as
//! `client` is for members): HELLO with the SPECTATOR flag, WELCOME role 2,
//! SPEC_REQ, the lane's records in order with the protocol's checks, acks,
//! ECHO keepalive, PATH_CHALLENGE answers, BYE. Tests use it, and SEY-13's
//! 32-spectator load on the TEST unit can drive it over UDP. It decodes
//! SPLR v1 (SEY-6, [`crate::splr`]) and the SEY-5 stand-in; it never
//! rebuilds a match.

use std::collections::BTreeMap;

use crate::dsseq::set_hash;
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::spect_codec::verbatim_decode;
use crate::spect_wire::*;
use crate::transport::*;

#[derive(Clone, Debug)]
pub struct SpectClientConfig {
    pub ticket: Ticket,
    pub session_id: u64,
    pub client_time_ms: u64,
    pub watch8: [u8; 8],
    pub rom_sha1: [u8; 20],
    pub link: LinkConfig,
    pub hello_interval_us: u64,
    /// sent once after WELCOME
    pub req: SpecReq,
    /// tests: never deliver (so never ack) R records
    pub no_ack: bool,
    /// 3.6 DURUM-ROLE: no SPEC_REQ after WELCOME (the match parent's uploader session only sends SPEC_SEED)
    pub no_req: bool,
}

impl SpectClientConfig {
    pub fn new(ticket: Ticket, session_id: u64, client_time_ms: u64, watch8: [u8; 8], rom_sha1: [u8; 20]) -> Self {
        SpectClientConfig {
            ticket,
            session_id: session_id.max(1),
            client_time_ms,
            watch8,
            rom_sha1,
            link: LinkConfig::default(),
            hello_interval_us: 250_000,
            req: SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: 0, resume_n: 0 },
            no_ack: false,
            no_req: false,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SpectClientState {
    Hello,
    Established,
    Rejected(u8),
    Closed(u8),
}

/// One DataSharing session as this spectator received it.
#[derive(Clone, Debug, Default)]
pub struct Watched {
    pub open: Option<SpecOpen>,
    pub assoc: Vec<SpecAssoc>,
    pub setups: Vec<SpecSetup>,
    pub events: Vec<SpecEvent>,
    /// set n -> set_hash(n, bitmap, data), as `probe::Station::set_hashes`
    pub set_hashes: BTreeMap<u64, u64>,
    pub next_n: u32,
    pub sets_records: u64,
    pub closed: bool,
    /// SEY-6: the SPLR decoder and the chunk it is in
    dec: Option<crate::splr::Decoder>,
    dec_chunk: Option<u32>,
}

pub struct SpectClient {
    pub cfg: SpectClientConfig,
    pub state: SpectClientState,
    link: Link,
    pub welcome: Option<Welcome>,
    last_hello_us: u64,
    last_echo_us: u64,
    side: BTreeMap<u32, SpectRecord>,
    items: Vec<OutItem>,
    req_sent: bool,
    pub sessions: Vec<Watched>,
    /// protocol errors seen (ordering, gaps, decode)
    pub errors: Vec<String>,
    pub room_end: bool,
    pub no_history: u64,
    pub records: u64,
    pub dgrams_rx: u64,
    /// B5-1 tests: Some = every R record, in delivery order (the live stream a stored replay is compared with)
    pub log: Option<Vec<SpectRecord>>,
    /// 3.6 DURUM-ROLE: the SPEC_SEED records received, in R order (the caller takes them)
    pub seeds: Vec<crate::seed_wire::SeedRec>,
    seed_side: BTreeMap<u32, crate::seed_wire::SeedRec>,
}

impl SpectClient {
    pub fn new(cfg: SpectClientConfig) -> Self {
        let keys = cfg.ticket.session_keys(cfg.session_id);
        let link = Link::new(cfg.link.clone(), cfg.session_id, keys.c2s, keys.s2c);
        SpectClient {
            cfg,
            state: SpectClientState::Hello,
            link,
            welcome: None,
            last_hello_us: 0,
            last_echo_us: 0,
            side: BTreeMap::new(),
            items: Vec::new(),
            req_sent: false,
            sessions: Vec::new(),
            errors: Vec::new(),
            room_end: false,
            no_history: 0,
            records: 0,
            dgrams_rx: 0,
            log: None,
            seeds: Vec::new(),
            seed_side: BTreeMap::new(),
        }
    }

    pub fn link(&self) -> &Link {
        &self.link
    }

    pub fn link_mut(&mut self) -> &mut Link {
        &mut self.link
    }

    /// Send another SPEC_REQ (replaces the earlier one).
    pub fn request(&mut self, q: SpecReq) {
        let _ = self.link.queue_r_raw(srt::SPEC_REQ, &SpectRecord::Req(q).encode_body(), 0, 0);
    }

    /// 3.6 DURUM-ROLE: queue one SPEC_SEED record (false = the link's R window is full: try again later).
    pub fn send_seed(&mut self, rec: &crate::seed_wire::SeedRec) -> bool {
        self.link.queue_r_raw(crate::seed_wire::SPEC_SEED, &rec.encode_body(), 0, 0).is_ok()
    }

    /// Leave (BYE QUIT) and stop.
    pub fn leave(&mut self, now: u64) -> Vec<Vec<u8>> {
        let item = OutItem { bytes: encode_framed(None, &Record::Bye(Bye { reason: bye_reason::QUIT })), prio: prio::CONTROL, key: 0, origin_us: 0 };
        self.state = SpectClientState::Closed(bye_reason::QUIT);
        self.link.build(now, vec![item], true, None).datagrams.into_iter().map(|d| d.bytes).collect()
    }

    pub fn poll(&mut self, now: u64) -> Vec<Vec<u8>> {
        match self.state {
            SpectClientState::Hello => {
                if self.last_hello_us == 0 || now >= self.last_hello_us + self.cfg.hello_interval_us {
                    self.last_hello_us = now;
                    let h = self.link.make_header(now, KIND_HELLO);
                    let hello = SpectHello {
                        proto: PROTO_VERSION,
                        ticket_id: self.cfg.ticket.id,
                        watch8: self.cfg.watch8,
                        rom_sha1: self.cfg.rom_sha1,
                        client_time_ms: self.cfg.client_time_ms,
                    };
                    let d = hello_datagram(&h, &hello, self.link.tx_key());
                    self.link.note_sent(now, d.len());
                    return vec![d];
                }
                return Vec::new();
            }
            SpectClientState::Rejected(_) | SpectClientState::Closed(_) => return Vec::new(),
            SpectClientState::Established => {}
        }
        if !self.req_sent && !self.cfg.no_req {
            self.req_sent = true;
            let q = self.cfg.req.clone();
            self.request(q);
        }
        // a spectator that does not ack (tests) still keeps its link alive
        let quiet = self.cfg.no_ack || now.saturating_sub(self.link.last_rx_us) >= 150_000;
        if quiet && now.saturating_sub(self.last_echo_us) >= 150_000 {
            self.last_echo_us = now;
            self.items.push(OutItem { bytes: encode_framed(None, &Record::Echo(Echo { nonce: now as u32, reply: false })), prio: prio::U, key: 0, origin_us: 0 });
        }
        if self.link.next_deadline(now).map_or(false, |t| t <= now) {
            self.link.on_timers(now);
        }
        let items = std::mem::take(&mut self.items);
        if items.is_empty() && !self.link.wants_flush(now) {
            return Vec::new();
        }
        self.link.build(now, items, false, None).datagrams.into_iter().map(|d| d.bytes).collect()
    }

    pub fn on_datagram(&mut self, now: u64, d: &[u8]) {
        let Ok(h) = Header::decode(d) else { return };
        if h.kind != KIND_DATA || !self.link.precheck(h.seq) {
            return;
        }
        let Ok(info) = self.link.receive(now, &h, d) else { return };
        self.dgrams_rx += 1;
        let frames = match parse_downlink(payload_of(&info.plain)) {
            Ok(f) => f,
            Err(e) => {
                self.errors.push(format!("decode: {:?}", e));
                return;
            }
        };
        for f in frames {
            match (f.rseq, f.rec) {
                (Some(rs), rec) => {
                    if self.cfg.no_ack {
                        continue;
                    }
                    let before = self.link.r_in_next();
                    if let Down::Spect(r) = rec {
                        if rs >= before && !self.side.contains_key(&rs) {
                            self.side.insert(rs, r);
                        }
                    } else if let Down::Seed(r) = rec {
                        if rs >= before && !self.seed_side.contains_key(&rs) {
                            self.seed_side.insert(rs, r);
                        }
                    }
                    let _ = self.link.recv_r(now, rs, Record::Nop);
                    let after = self.link.r_in_next();
                    for q in before..after {
                        if let Some(r) = self.side.remove(&q) {
                            self.on_record(r);
                        }
                        if let Some(r) = self.seed_side.remove(&q) {
                            self.seeds.push(r);
                        }
                    }
                    self.side.retain(|k, _| *k >= after);
                    self.seed_side.retain(|k, _| *k >= after);
                }
                (None, Down::Welcome(w)) => {
                    if self.state == SpectClientState::Hello {
                        self.state = SpectClientState::Established;
                    }
                    self.welcome = Some(w);
                }
                (None, Down::Member(Record::Reject(r))) => {
                    if self.state == SpectClientState::Hello {
                        self.state = SpectClientState::Rejected(r.reason);
                    }
                }
                (None, Down::Member(Record::Bye(b))) => self.state = SpectClientState::Closed(b.reason),
                (None, Down::Member(Record::PathChallenge(x))) => {
                    self.items.push(OutItem { bytes: encode_framed(None, &Record::PathResponse(x)), prio: prio::CONTROL, key: 0, origin_us: 0 });
                }
                _ => {}
            }
        }
    }

    fn cur(&mut self) -> Option<&mut Watched> {
        self.sessions.last_mut().filter(|w| !w.closed)
    }

    fn on_record(&mut self, r: SpectRecord) {
        self.records += 1;
        if let Some(l) = self.log.as_mut() {
            l.push(r.clone());
        }
        match r {
            SpectRecord::Open(o) => {
                if self.cur().is_some() {
                    // a new request restarted the stream (or a protocol error)
                    if let Some(w) = self.cur() {
                        w.closed = true;
                    }
                }
                let next_n = o.first_n;
                self.sessions.push(Watched { open: Some(o), next_n, ..Default::default() });
            }
            SpectRecord::Assoc(a) => match self.cur() {
                Some(w) if w.open.as_ref().map(|o| o.ds_epoch) == Some(a.ds_epoch) => w.assoc.push(a),
                _ => self.errors.push("SPEC_ASSOC outside a session".into()),
            },
            SpectRecord::Setup(s) => match self.cur() {
                Some(w) if w.open.as_ref().map(|o| o.ds_epoch) == Some(s.ds_epoch) => w.setups.push(s),
                _ => self.errors.push("SPEC_SETUP outside a session".into()),
            },
            SpectRecord::Sets(s) => {
                let mut err = None;
                match self.cur() {
                    Some(w) if w.open.as_ref().map(|o| o.ds_epoch) == Some(s.ds_epoch) => {
                        if w.assoc.is_empty() && w.open.as_ref().map_or(false, |o| o.first_n == 0) {
                            err = Some("SPEC_SETS before SPEC_ASSOC".to_string());
                        }
                        if s.first_n != w.next_n {
                            err = Some(format!("gap: got {} want {}", s.first_n, w.next_n));
                        }
                        let codec = w.open.as_ref().map_or(0, |o| o.codec);
                        let open_dl = w.open.as_ref().map_or(0, |o| o.data_len);
                        if s.codec != codec {
                            err = Some(format!("codec {} in a session of codec {}", s.codec, codec));
                        } else if codec == CODEC_SPLR1 {
                            // reset at a chunk start, and whenever a record is of another chunk
                            let chunk = s.first_n / crate::splr::CHUNK_SETS;
                            if s.flags & sets_flags::CHUNK_START != 0 || w.dec_chunk != Some(chunk) {
                                w.dec.get_or_insert_with(Default::default).reset();
                            }
                            w.dec_chunk = Some(chunk);
                            let mut sets = Vec::new();
                            let dec = w.dec.get_or_insert_with(Default::default);
                            match dec.decode(&s.data, s.count as usize, &mut sets) {
                                Ok(()) => {
                                    for (i, x) in sets.iter().enumerate() {
                                        if x.n != s.first_n.wrapping_add(i as u32) || x.epoch != s.ds_epoch {
                                            err = Some(format!("set {}/{} in a record from {}", x.epoch, x.n, s.first_n));
                                        } else if x.data_len != open_dl || (x.bitmap != 0 && !ds_slots_ok(x.bitmap, x.data_len)) {
                                            err = Some(format!("set {} breaks the slot rules", x.n));
                                        }
                                        w.set_hashes.insert(x.n as u64, set_hash(x.n as u64, x.bitmap, &x.data));
                                    }
                                }
                                Err(e) => {
                                    w.dec_chunk = None;
                                    err = Some(format!("SPLR decode: {e:?}"));
                                }
                            }
                        } else if codec == CODEC_VERBATIM_STANDIN {
                            match verbatim_decode(&s.data, s.count as usize) {
                                Some(sets) => {
                                    for (i, (n, bm, _dl, data)) in sets.iter().enumerate() {
                                        if *n != s.first_n + i as u32 {
                                            err = Some(format!("set n {} in a record from {}", n, s.first_n));
                                        }
                                        w.set_hashes.insert(*n as u64, set_hash(*n as u64, *bm, data));
                                    }
                                }
                                None => err = Some("stand-in decode".into()),
                            }
                        }
                        w.sets_records += 1;
                        w.next_n = s.first_n + s.count as u32;
                    }
                    _ => err = Some("SPEC_SETS outside a session".into()),
                }
                if let Some(e) = err {
                    self.errors.push(e);
                }
            }
            SpectRecord::Event(e) => match e.kind {
                ev::ROOM_END => self.room_end = true,
                ev::NO_HISTORY => self.no_history += 1,
                _ => match self.cur() {
                    Some(w) if w.open.as_ref().map(|o| o.ds_epoch) == Some(e.ds_epoch) => {
                        if e.kind == ev::CLOSE {
                            if e.n.wrapping_add(1) != w.next_n && !(w.next_n == 0 && e.n == 0) {
                                let msg = format!("CLOSE final_n {} after set {}", e.n, w.next_n.wrapping_sub(1));
                                w.events.push(e);
                                w.closed = true;
                                self.errors.push(msg);
                                return;
                            }
                            w.closed = true;
                        }
                        w.events.push(e);
                    }
                    _ => self.errors.push(format!("event {} outside a session", e.kind)),
                },
            },
            SpectRecord::Req(_) => self.errors.push("SPEC_REQ from the relay".into()),
        }
    }
}
