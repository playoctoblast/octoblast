//! Reference runner-side endpoint (sans-IO). This is what the C++
//! `wm_net.cpp` client thread implements; `netprobe` and the tests use it.
//!
//! - HELLO (256 B, padded) every 250 ms until WELCOME (or REJECT).
//! - One datagram per emulated frame ([`Client::frame`]) carrying acks,
//!   every unacked DS_INPUT and the DS_ACK (next set needed + SACK).
//! - R records ([`Client::send_r`]) and replies go out immediately on the
//!   next [`Client::poll`].
//! - DS_SET records are buffered from K_s on (even before the local Start)
//!   and handed to the game strictly in order ([`Client::ds_take_set`]).
//! - Answers PATH_CHALLENGE with PATH_RESPONSE.
//! - A child forgets its DataSharing state on its own DISASSOC and on
//!   PARENT_STATE RESET/ENDED/LOST: epochs belong to the parent's session
//!   and a restarted host may count them from 1 again (PROTOCOL.md §6).
//! - V22 online party ([`Client::set_party`]): an owner of `nv` virtual
//!   stations sends the keys of every unacked input as PARTY_INPUT right
//!   before the DS_INPUT of the same inputs, in the same datagram
//!   (PROTOCOL.md §7 item 12), when the relay's WELCOME has server_flags
//!   PARTY.

use std::collections::{BTreeMap, VecDeque};

use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::transport::*;

#[derive(Clone, Debug)]
pub struct ClientConfig {
    pub ticket: Ticket,
    pub mac: [u8; 6],
    pub build_hash: [u8; 8],
    pub rom_sha1: [u8; 20],
    pub link: LinkConfig,
    pub hello_interval_us: u64,
    /// Wall clock (Unix ms) for the HELLO freshness check.
    pub client_time_ms: u64,
    /// Random, non-zero; also the HELLO nonce.
    pub session_id: u64,
}

impl ClientConfig {
    pub fn new(ticket: Ticket, session_id: u64, client_time_ms: u64) -> Self {
        ClientConfig {
            ticket,
            mac: [0x00, 0x09, 0xBF, 0, 0, 1],
            build_hash: [0; 8],
            rom_sha1: [0; 20],
            link: LinkConfig::default(),
            hello_interval_us: 250_000,
            client_time_ms,
            session_id: session_id.max(1),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ClientState {
    Hello,
    Established,
    Rejected(u8),
    Closed(u8),
}

#[derive(Clone, Debug, PartialEq)]
pub enum ClientEvent {
    Welcome(Welcome),
    Rejected(u8),
    Bye(u8),
    /// In-order R-lane record (DS_OPEN/DS_CLOSE are surfaced too).
    R(Record),
    Beacon(Beacon),
    Stats(Stats),
    EchoReply(u32),
}

#[derive(Clone, Debug, Default, serde::Serialize)]
pub struct ClientStats {
    pub sets_rx: u64,
    pub sets_dup: u64,
    pub sets_stale: u64,
    pub sets_out_of_window: u64,
    pub sets_taken: u64,
    pub inputs_queued: u64,
    pub input_records_tx: u64,
    pub r_queue_full: u64,
    pub rx_bad: u64,
    pub path_responses: u64,
}

#[derive(Clone, Debug)]
pub struct ClientDs {
    pub epoch: u32,
    pub aid: u8,
    pub l: u32,
    pub k: u64,
    pub j: u64,
    pub port: u8,
    pub data_len: u16,
    pub aid_bitmap: u16,
    /// DS_OPEN flags (ds_open_flags::KIDS_AT_OPEN: the host's kids_at_open)
    pub flags: u8,
    next_deliver: u64,
    recv_next: u64,
    received: BTreeMap<u64, DsSet>,
    inputs: VecDeque<Vec<u8>>,
    /// V22: the virtual stations' keys of each unacked input (nv each).
    party_keys: VecDeque<Vec<u16>>,
    input_base: u64,
    next_input: u64,
    /// M6 fix: the relay closed this session gracefully (DS_CLOSE FINAL):
    /// the last composed set. A child keeps receiving, acking and handing
    /// out sets up to it -- also across the DISASSOC / PARENT_STATE
    /// RESET|ENDED that follow -- and forgets the session once it is handed
    /// out and acked (a newer DS_OPEN or PARENT_STATE LOST end it at once).
    /// No inputs are sent any more.
    pub final_n: Option<u64>,
}

impl ClientDs {
    pub fn next_deliver(&self) -> u64 {
        self.next_deliver
    }
    pub fn recv_next(&self) -> u64 {
        self.recv_next
    }
    pub fn unacked_inputs(&self) -> usize {
        self.inputs.len()
    }
    pub fn next_input(&self) -> u64 {
        self.next_input
    }
    pub fn buffered(&self) -> usize {
        self.received.len()
    }
    pub fn closing(&self) -> bool {
        self.final_n.is_some()
    }
}

pub struct Client {
    pub cfg: ClientConfig,
    pub state: ClientState,
    link: Link,
    events: VecDeque<ClientEvent>,
    pub ds: Option<ClientDs>,
    items: Vec<OutItem>,
    last_hello_us: u64,
    frame_due: bool,
    pub welcome: Option<Welcome>,
    pub stats: ClientStats,
    /// V22: virtual stations owned by this runner (0 = none).
    party_nv: u8,
}

impl Client {
    pub fn new(cfg: ClientConfig) -> Self {
        let keys = cfg.ticket.session_keys(cfg.session_id);
        let link = Link::new(cfg.link.clone(), cfg.session_id, keys.c2s, keys.s2c);
        Client {
            cfg,
            state: ClientState::Hello,
            link,
            events: VecDeque::new(),
            ds: None,
            items: Vec::new(),
            last_hello_us: 0,
            frame_due: false,
            welcome: None,
            stats: ClientStats::default(),
            party_nv: 0,
        }
    }

    pub fn link(&self) -> &Link {
        &self.link
    }

    /// Test/fuzz access to the link (raw datagrams).
    pub fn link_mut(&mut self) -> &mut Link {
        &mut self.link
    }

    pub fn is_established(&self) -> bool {
        self.state == ClientState::Established
    }

    fn is_child(&self) -> bool {
        self.welcome.as_ref().map_or(false, |w| w.role == role::CHILD)
    }

    pub fn take_events(&mut self) -> Vec<ClientEvent> {
        self.events.drain(..).collect()
    }

    // ------------------------------------------------------------ app API

    /// Queue an R-lane record. `sparse` records are repeated in the next 2
    /// datagrams as well.
    pub fn send_r(&mut self, rec: &Record, sparse: bool) -> bool {
        match self.link.queue_r(rec, 0, sparse, 0) {
            Ok(_) => true,
            Err(()) => {
                self.stats.r_queue_full += 1;
                false
            }
        }
    }

    /// Queue an unreliable record (BEACON, ECHO, BYE) for the next datagram.
    pub fn send_u(&mut self, rec: &Record) {
        if matches!(rec, Record::Beacon(_)) {
            self.items.retain(|i| i.bytes.first() != Some(&rt::BEACON));
        }
        let p = if matches!(rec, Record::Bye(_)) {
            prio::CONTROL
        } else {
            prio::U
        };
        self.items.push(OutItem {
            bytes: encode_framed(None, rec),
            prio: p,
            key: 0,
            origin_us: 0,
        });
    }

    /// Mark the start of an emulated frame: the next `poll` sends at least
    /// one datagram (inputs, acks, keepalive).
    pub fn frame(&mut self) {
        self.frame_due = true;
    }

    /// Game consumed a set: the next set in order, if it has arrived.
    pub fn ds_take_set(&mut self) -> Option<DsSet> {
        let ds = self.ds.as_mut()?;
        let n = ds.next_deliver;
        let s = ds.received.remove(&n)?;
        ds.next_deliver += 1;
        self.stats.sets_taken += 1;
        Some(s)
    }

    /// Peek whether the next set is buffered.
    pub fn ds_has_set(&self) -> bool {
        self.ds
            .as_ref()
            .map_or(false, |d| d.received.contains_key(&d.next_deliver))
    }

    /// V22: this runner owns `nv` virtual stations (0..=7, the length of
    /// its launch's party list): every input carries their keys.
    pub fn set_party(&mut self, nv: u8) {
        self.party_nv = nv.min(PARTY_NV_MAX);
    }

    pub fn party_nv(&self) -> u8 {
        self.party_nv
    }

    /// Whether PARTY_INPUT goes out: owner of virtual stations, and the
    /// relay said it takes it (WELCOME server_flags PARTY).
    pub fn party_active(&self) -> bool {
        self.party_nv > 0 && self.welcome.as_ref().map_or(false, |w| w.server_flags & server_flags::PARTY != 0)
    }

    /// Station input produced after a successful Step. Returns its index.
    /// An owner's virtual stations send no keys with it (all 0).
    pub fn ds_push_input(&mut self, data: Vec<u8>) -> Option<u64> {
        self.ds_push_input_keys(data, &[])
    }

    /// V22: [`Client::ds_push_input`] with the virtual stations' keys of
    /// this input, sampled with it (key order = the launch's party list;
    /// missing entries are 0, bits outside 0x2FFF are dropped).
    pub fn ds_push_input_keys(&mut self, data: Vec<u8>, keys: &[u16]) -> Option<u64> {
        let nv = self.party_nv as usize;
        let ds = self.ds.as_mut()?;
        if data.len() != ds.data_len as usize || ds.closing() {
            return None;
        }
        let i = ds.next_input;
        let mut k = vec![0u16; nv];
        for (v, x) in keys.iter().take(nv).enumerate() {
            k[v] = x & PARTY_KEY_MASK;
        }
        ds.party_keys.push_back(k);
        ds.inputs.push_back(data);
        ds.next_input += 1;
        self.stats.inputs_queued += 1;
        Some(i)
    }

    // ------------------------------------------------------------ IO

    pub fn on_datagram(&mut self, now: u64, d: &[u8]) {
        let h = match Header::decode(d) {
            Ok(h) => h,
            Err(_) => {
                self.stats.rx_bad += 1;
                return;
            }
        };
        if h.kind != KIND_DATA || h.session_id != self.cfg.session_id {
            self.stats.rx_bad += 1;
            return;
        }
        let plain = match self.link.receive(now, &h, d) {
            Ok(i) => i.plain,
            Err(_) => {
                self.stats.rx_bad += 1;
                return;
            }
        };
        let frames = match parse_records(payload_of(&plain)) {
            Ok(f) => f,
            Err(_) => {
                self.stats.rx_bad += 1;
                return;
            }
        };
        for f in frames {
            match f.rseq {
                Some(s) => {
                    for r in self.link.recv_r(now, s, f.rec) {
                        self.on_r(r);
                    }
                }
                None => self.on_unreliable(f.rec),
            }
        }
    }

    fn on_r(&mut self, r: Record) {
        match &r {
            Record::Nop => return,
            Record::DsOpen(o) => {
                let newer = self.ds.as_ref().map_or(true, |d| o.ds_epoch > d.epoch);
                if newer {
                    self.ds = Some(ClientDs {
                        epoch: o.ds_epoch,
                        aid: o.aid,
                        l: o.l as u32,
                        k: o.k as u64,
                        j: o.j as u64,
                        port: o.port,
                        data_len: o.data_len,
                        aid_bitmap: o.aid_bitmap,
                        flags: o.flags,
                        next_deliver: o.k as u64,
                        recv_next: o.k as u64,
                        received: BTreeMap::new(),
                        inputs: VecDeque::new(),
                        party_keys: VecDeque::new(),
                        input_base: 0,
                        next_input: 0,
                        final_n: None,
                    });
                }
            }
            Record::DsClose(c) => {
                let child = self.is_child();
                if let Some(d) = self.ds.as_mut().filter(|d| d.epoch == c.ds_epoch) {
                    match c.final_n {
                        Some(f) if child && d.next_deliver <= f as u64 => d.final_n = Some(f as u64),
                        _ => self.ds = None,
                    }
                }
            }
            // a gracefully closed session (final_n) survives the deauth and
            // the parent's RESET/ENDED that follow its DS_CLOSE
            Record::Disassoc(_) if self.is_child() => {
                if !self.ds.as_ref().map_or(false, |d| d.closing()) {
                    self.ds = None
                }
            }
            Record::ParentState(p) if matches!(p.state, parent_state::RESET | parent_state::ENDED) => {
                if !self.ds.as_ref().map_or(false, |d| d.closing()) {
                    self.ds = None
                }
            }
            Record::ParentState(p) if p.state == parent_state::LOST => self.ds = None,
            _ => {}
        }
        self.events.push_back(ClientEvent::R(r));
    }

    fn on_unreliable(&mut self, r: Record) {
        match r {
            Record::Welcome(w) => {
                if self.state == ClientState::Hello {
                    self.state = ClientState::Established;
                    self.welcome = Some(w.clone());
                    self.events.push_back(ClientEvent::Welcome(w));
                }
            }
            Record::Reject(x) => {
                self.state = ClientState::Rejected(x.reason);
                self.events.push_back(ClientEvent::Rejected(x.reason));
            }
            Record::Bye(x) => {
                self.state = ClientState::Closed(x.reason);
                self.events.push_back(ClientEvent::Bye(x.reason));
            }
            Record::PathChallenge(c) => {
                self.stats.path_responses += 1;
                self.items.push(OutItem {
                    bytes: encode_framed(None, &Record::PathResponse(c)),
                    prio: prio::CONTROL,
                    key: 0,
                    origin_us: 0,
                });
            }
            Record::Beacon(b) => self.events.push_back(ClientEvent::Beacon(b)),
            Record::Stats(s) => self.events.push_back(ClientEvent::Stats(s)),
            Record::Echo(e) => {
                if e.reply {
                    self.events.push_back(ClientEvent::EchoReply(e.nonce));
                }
            }
            Record::DsSet(s) => self.on_set(s),
            // consumed by the link (Link::receive)
            Record::SackExt(_) => {}
            Record::DsAck(a) => {
                if let Some(ds) = self.ds.as_mut() {
                    if a.ds_epoch == ds.epoch {
                        let next = a.next as u64;
                        while ds.input_base < next && !ds.inputs.is_empty() {
                            ds.inputs.pop_front();
                            ds.party_keys.pop_front();
                            ds.input_base += 1;
                        }
                    }
                }
            }
            _ => self.stats.rx_bad += 1,
        }
    }

    fn on_set(&mut self, s: DsSet) {
        let Some(ds) = self.ds.as_mut() else {
            self.stats.sets_stale += 1;
            return;
        };
        if s.ds_epoch != ds.epoch || s.data_len != ds.data_len {
            self.stats.sets_stale += 1;
            return;
        }
        let n = s.n as u64;
        if ds.final_n.map_or(false, |f| n > f) {
            self.stats.sets_stale += 1;
            return;
        }
        if n < ds.recv_next || ds.received.contains_key(&n) || n < ds.next_deliver {
            self.stats.sets_dup += 1;
            return;
        }
        if n >= ds.recv_next + 128 {
            self.stats.sets_out_of_window += 1;
            return;
        }
        self.stats.sets_rx += 1;
        ds.received.insert(n, s);
        while ds.received.contains_key(&ds.recv_next) {
            ds.recv_next += 1;
        }
    }

    fn ds_items(&mut self) -> Vec<OutItem> {
        let mut v = Vec::new();
        let Some(ds) = self.ds.as_ref() else {
            return v;
        };
        // DS_ACK: next set needed + SACK of later sets
        let mut sack = 0u32;
        for (&n, _) in ds.received.range(ds.recv_next + 1..ds.recv_next + 33) {
            sack |= 1 << (n - ds.recv_next - 1);
        }
        v.push(OutItem {
            bytes: encode_framed(
                None,
                &Record::DsAck(DsAck {
                    ds_epoch: ds.epoch,
                    next: ds.recv_next as u32,
                    sack,
                }),
            ),
            prio: prio::F,
            key: 0,
            origin_us: 0,
        });
        if ds.closing() {
            return v;   // M6 fix: a closed session takes no more inputs
        }
        // every unacked input, newest first priority-wise but in order
        let dl = ds.data_len as usize;
        let party = self.party_nv > 0 && self.welcome.as_ref().map_or(false, |w| w.server_flags & server_flags::PARTY != 0);
        if party {
            // V22: PARTY_INPUT [a,b] + DS_INPUT [a,b] as one item (one
            // datagram, keys first), the pair within MAX_RECORD
            let nv = self.party_nv as usize;
            let per_rec = ((MAX_RECORD - 2 * (3 + 12)) / (dl + 2 * nv)).clamp(1, 255);
            let mut i = 0usize;
            while i < ds.inputs.len() {
                let cnt = (ds.inputs.len() - i).min(per_rec);
                let first_i = (ds.input_base + i as u64) as u32;
                let mut data = Vec::with_capacity(cnt * dl);
                let mut keys = Vec::with_capacity(cnt * nv);
                for (x, k) in ds.inputs.iter().zip(ds.party_keys.iter()).skip(i).take(cnt) {
                    data.extend_from_slice(x);
                    keys.extend(k.iter().copied().chain(std::iter::repeat(0)).take(nv));
                }
                let mut bytes = encode_framed(
                    None,
                    &Record::PartyInput(PartyInput {
                        ds_epoch: ds.epoch,
                        first_i,
                        count: cnt as u8,
                        nv: nv as u8,
                        keys,
                    }),
                );
                bytes.extend(encode_framed(
                    None,
                    &Record::DsInput(DsInput { ds_epoch: ds.epoch, first_i, count: cnt as u8, data_len: ds.data_len, data }),
                ));
                v.push(OutItem { bytes, prio: prio::F, key: 0, origin_us: 0 });
                self.stats.input_records_tx += 1;
                i += cnt;
            }
            return v;
        }
        let per_rec = ((MAX_RECORD - 3 - 12) / dl).clamp(1, 255);
        let mut i = 0usize;
        while i < ds.inputs.len() {
            let cnt = (ds.inputs.len() - i).min(per_rec);
            let mut data = Vec::with_capacity(cnt * dl);
            for x in ds.inputs.iter().skip(i).take(cnt) {
                data.extend_from_slice(x);
            }
            v.push(OutItem {
                bytes: encode_framed(
                    None,
                    &Record::DsInput(DsInput {
                        ds_epoch: ds.epoch,
                        first_i: (ds.input_base + i as u64) as u32,
                        count: cnt as u8,
                        data_len: ds.data_len,
                        data,
                    }),
                ),
                prio: prio::F,
                key: 0,
                origin_us: 0,
            });
            self.stats.input_records_tx += 1;
            i += cnt;
        }
        v
    }

    /// Datagrams to send now.
    pub fn poll(&mut self, now: u64) -> Vec<Vec<u8>> {
        match self.state {
            ClientState::Hello => {
                if self.last_hello_us == 0 || now >= self.last_hello_us + self.cfg.hello_interval_us {
                    self.last_hello_us = now;
                    let h = self.link.make_header(now, KIND_HELLO);
                    let hello = Hello {
                        proto: PROTO_VERSION,
                        ticket_id: self.cfg.ticket.id,
                        mac: self.cfg.mac,
                        build_hash: self.cfg.build_hash,
                        rom_sha1: self.cfg.rom_sha1,
                        client_time_ms: self.cfg.client_time_ms,
                    };
                    let d = build_hello(&h, &hello, self.link.tx_key());
                    self.link.note_sent(now, d.len());
                    return vec![d];
                }
                return Vec::new();
            }
            ClientState::Rejected(_) | ClientState::Closed(_) => return Vec::new(),
            ClientState::Established => {}
        }
        if self.link.next_deadline(now).map_or(false, |t| t <= now) {
            self.link.on_timers(now);
        }
        let force = self.frame_due;
        let mut items = std::mem::take(&mut self.items);
        if force {
            items.extend(self.ds_items());
            // M6 fix: a gracefully closed session is forgotten once its final
            // set is handed out and acked (this datagram carries that ack,
            // which ends the relay's drain)
            if self.ds.as_ref().map_or(false, |d| d.final_n.map_or(false, |f| d.next_deliver > f)) {
                self.ds = None;
            }
        }
        if items.is_empty() && !force && !self.link.wants_flush(now) {
            return Vec::new();
        }
        let res = self.link.build(now, items, force, None);
        if !res.datagrams.is_empty() {
            self.frame_due = false;
        }
        res.datagrams.into_iter().map(|d| d.bytes).collect()
    }

    /// Earliest time `poll` needs to run again (excluding frame ticks).
    pub fn next_deadline(&self, now: u64) -> u64 {
        match self.state {
            ClientState::Hello => self.last_hello_us + self.cfg.hello_interval_us,
            ClientState::Established => {
                if !self.items.is_empty() || self.link.wants_flush(now) {
                    now
                } else {
                    self.link.next_deadline(now).unwrap_or(now + 50_000)
                }
            }
            _ => now + 1_000_000,
        }
    }
}
