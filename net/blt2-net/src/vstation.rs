//! V22 online party, relay side (docs/V22_PARTY_NET.md; ACIK_ISLER
//! V22-ONLINE-PARTI, PLAN §8.1 ruling 44): players 2..8 of one device join a
//! LAN or internet room as *virtual stations* driven by its pads. A virtual
//! station has no session, no ticket and no game of its own: the relay plays
//! it, as Y1's in-process peer did (`app20/session/party.cpp` `VChild`,
//! ported byte for byte: 180,516 records on the real game), and the owner's
//! runner only sends its keys (PARTY_INPUT, PROTOCOL.md §7 item 12).
//!
//! - [`VStation`]: the sans-IO virtual child (one frame = 16.715 ms of relay
//!   time): MB lobby on port 1 (zeros until "send your request", request
//!   pieces 7/1..4,0 with MBUserInfo{color, playerNo 1, name}, type 8 after
//!   DL_FILEINFO, 10 after the first DATA block, 11 once after BOOTREQ, then
//!   it leaves), the match (tgid + 1: SSID token 0 exactly as Y1, the
//!   save-file rule; port-14 "begin" answered once with 00 00 03 00 01 00 00
//!   00), MAC `02:B1:2F:5A:00:<slot>`.
//! - [`PartyRoom`]: the room's virtual stations and the state Y1's PartyPeer
//!   kept about the host (BSS, entry, lobby or match, the association pace:
//!   20 frames after the entry opens, 10 after a match STARTED, one per
//!   frame, retries after 60). A virtual station associates only after its
//!   owner has associated in that bss_epoch (owner = parent: the Y1 timing)
//!   and leaves with its owner.
//! - the relay glue (`impl Relay`, this module is a child of `relay` so the
//!   hooks there stay one line each): ASSOC_REQ through the association
//!   broker, ASSOC_RESP / DISASSOC / WM_ROUND for its aid to the machine,
//!   replies on the K1 ghost path, DataSharing late join as a member driven
//!   by its owner (`dsseq` [`crate::dsseq::Sequencer::set_driven`]), K1 for a
//!   whole device, STATS mirrored from the owner.

use std::collections::HashMap;

use super::{push_ring, Assoc, Relay};
use crate::dsseq;
use crate::proto::wire::*;

/// Default of `RelayConfig::party`: like K1, on in TEST builds and off in a
/// `live-release` build. `blt2-server --party on|off` / `BLT2_PARTY=0|1`.
pub const PARTY_DEFAULT: bool = !cfg!(feature = "live-release");

/// Y1 pacing, in frames (party.cpp kLobbyDelay, kMatchDelay, kRetryFrames).
pub const LOBBY_DELAY_FRAMES: u64 = 20;
pub const MATCH_DELAY_FRAMES: u64 = 10;
pub const RETRY_FRAMES: u64 = 60;

/// With the party flag off a PARTY_INPUT is what it was before V22: an
/// unknown record that rejects the whole datagram.
pub fn reject_party_off(frames: Vec<Framed>) -> WireResult<Vec<Framed>> {
    if frames.iter().any(|f| matches!(f.rec, Record::PartyInput(_))) {
        return Err(WireError::UnknownRecord(rt::PARTY_INPUT));
    }
    Ok(frames)
}

/// The in-game name of a virtual station: the game takes an ASCII subset of
/// at most 10 characters (party.cpp clean_name, the launcher's runner_name);
/// nothing left -> `P<slot+1>`.
pub fn game_name(name: &str, slot: u8) -> String {
    let mut o: String = name.chars().filter(|c| (' '..='~').contains(c)).take(10).collect();
    while o.ends_with(' ') {
        o.pop();
    }
    if o.is_empty() {
        format!("P{}", slot as u32 + 1)
    } else {
        o
    }
}

/// The MAC of a virtual station (locally administered unicast, never a
/// Nintendo OUI, so different from every HELLO mac).
pub fn vstation_mac(slot: u8) -> [u8; 6] {
    [0x02, 0xB1, 0x2F, 0x5A, 0x00, slot]
}

/// One virtual station of a room (from the lobby's StartGame).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct VirtualSpec {
    pub slot: u8,
    pub owner_slot: u8,
    /// MBUserInfo name (already [`game_name`]-cleaned by the lobby; cleaned
    /// again here).
    pub name: String,
    /// MBUserInfo favoriteColor 0..15.
    pub color: u8,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum St {
    Idle,
    Requested,
    Assoc,
    /// K1: its owner was lost in the match; the relay answers for it.
    Statue,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mb {
    Fresh,
    Request,
    Accept,
    Done,
    Boot,
}

#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct VCounters {
    pub assocs: u64,
    pub replies: u64,
    pub mb_msgs: [u64; 16],
    pub p14_begin: u64,
    pub p14_setup: u64,
    pub p14_end: u64,
    pub acks: u64,
    pub kicked: u64,
    pub left: u64,
    pub refused: u64,
}

/// The Y1 virtual child (party.cpp `VChild`), one per virtual slot.
#[derive(Clone, Debug)]
pub struct VStation {
    pub spec: VirtualSpec,
    pub mac: [u8; 6],
    /// MB request data (5 pieces x 6 bytes)
    req: [u8; 30],
    pub st: St,
    req_id: u16,
    pub bss: u32,
    pub ae: u32,
    pub aid: u8,
    /// this association is the match session
    pub is_match: bool,
    /// booted from the MB lobby: the next association is the match
    pub mb_done: bool,
    pub mb: Mb,
    piece: usize,
    /// last MB message (its bytes 1..7 stay "stale")
    last: [u8; 8],
    leave_after_reply: bool,
    ack_pending: bool,
    p14_seq: u16,
    rx_seq: [u16; 16],
    retry_frame: u64,
    /// the MB lobby epoch it booted from (never rejoined)
    booted_bss: u32,
    pub c: VCounters,
}

impl VStation {
    pub fn new(spec: VirtualSpec) -> VStation {
        let name: Vec<u16> = game_name(&spec.name, spec.slot).chars().map(|c| c as u16).collect();
        let mut req = [0u8; 30];
        // request data (golden L4): game id, player info
        // {colour | player number 1 << 4, name length, name}, version, file id
        req[0] = 0x00;
        req[1] = 0x07;
        req[4] = (spec.color & 0x0F) | 0x10;
        req[5] = name.len().min(10) as u8;
        for i in 0..10 {
            let ch = name.get(i).copied().unwrap_or(0);
            req[6 + 2 * i] = ch as u8;
            req[7 + 2 * i] = (ch >> 8) as u8;
        }
        req[26] = 0x01; // version 1
        VStation {
            mac: vstation_mac(spec.slot),
            spec,
            req,
            st: St::Idle,
            req_id: 0,
            bss: 0,
            ae: 0,
            aid: 0,
            is_match: false,
            mb_done: false,
            mb: Mb::Fresh,
            piece: 1,
            last: [0; 8],
            leave_after_reply: false,
            ack_pending: false,
            p14_seq: 1,
            rx_seq: [1; 16],
            retry_frame: 0,
            booted_bss: 0,
            c: VCounters::default(),
        }
    }

    pub fn slot(&self) -> u8 {
        self.spec.slot
    }

    /// The MB request data (tests: the bytes Y1 sends).
    pub fn request_data(&self) -> [u8; 30] {
        self.req
    }

    fn leave(&mut self, why: &str) -> Disassoc {
        let d = Disassoc {
            bss_epoch: self.bss,
            assoc_epoch: self.ae,
            aid: self.aid,
            origin: disassoc_origin::CHILD,
            reason: 3,
            child_slot: self.spec.slot,
        };
        self.st = St::Idle;
        self.c.left += 1;
        let _ = why;
        d
    }

    /// The parent's MP frame ([wmHeader][body], wm_hle.cpp make_port_packet):
    /// the packets addressed to this child, after the sequential-port
    /// duplicate filter (parse_port_packet's rules). Returns a DISASSOC
    /// when the frame made it leave (kick, room full).
    fn handle_frame(&mut self, f: &[u8], frame: u64) -> Option<Disassoc> {
        if f.len() < 2 {
            return None;
        }
        let wmh = u16::from_le_bytes([f[0], f[1]]);
        let d = &f[2..];
        let length = d.len() as i64;
        let (mut rest, mut pos) = (length, 0i64);
        let mut first = true;
        let le16 = |at: i64| -> u16 { u16::from_le_bytes([d[at as usize], d[at as usize + 1]]) };
        while rest > 0 {
            let hdr = if first {
                first = false;
                wmh
            } else {
                if pos + 2 > length {
                    return None;
                }
                let h = le16(pos);
                pos += 2;
                rest -= 2;
                h
            };
            let mut len = ((hdr & 0xFF) as i64) << 1;
            if len == 0 {
                len = 512;
            }
            let (dstf, seqf) = (hdr & 0x1000 != 0, hdr & 0x800 != 0);
            let plen = len + if seqf { 2 } else { 0 } + if dstf { 2 } else { 0 };
            rest -= plen;
            if rest < 0 {
                return None;
            }
            let port = ((hdr >> 8) & 0xF) as usize;
            let contents = pos;
            let footer = pos + len;
            pos += plen;
            if dstf && le16(footer + if seqf { 2 } else { 0 }) & (1u16 << self.aid) == 0 {
                continue;
            }
            if seqf {
                let seq2 = le16(footer).wrapping_mul(2);
                let cur = &mut self.rx_seq[port];
                if *cur & 1 != 0 {
                    *cur = seq2;
                } else {
                    if cur.wrapping_sub(seq2) < 0x100 {
                        continue; // duplicate
                    }
                    *cur = seq2;
                }
            }
            let p = &d[contents as usize..(contents + len) as usize];
            if let Some(dis) = self.on_packet(port as u8, p, frame) {
                return Some(dis);
            }
        }
        None
    }

    fn on_packet(&mut self, port: u8, p: &[u8], frame: u64) -> Option<Disassoc> {
        if !self.is_match && port == 1 && !p.is_empty() {
            let t = p[0];
            if t < 16 {
                self.c.mb_msgs[t as usize] += 1;
            }
            match t {
                1 => {
                    // "send your request"
                    if matches!(self.mb, Mb::Fresh | Mb::Accept | Mb::Done) {
                        self.mb = Mb::Request;
                    }
                }
                2 => {
                    // kick
                    self.c.kicked += 1;
                    self.leave_after_reply = false;
                    let d = self.leave("kicked by the MB parent");
                    self.retry_frame = frame + RETRY_FRAMES;
                    return Some(d);
                }
                3 => {
                    // DL_FILEINFO: accept it
                    if matches!(self.mb, Mb::Fresh | Mb::Request) {
                        self.mb = Mb::Accept;
                    }
                }
                4 => {
                    // DATA block: no download, report finished (§4.1)
                    if self.mb != Mb::Boot {
                        self.mb = Mb::Done;
                    }
                }
                5 => self.mb = Mb::Boot, // BOOTREQ
                6 => {
                    // MEMBER_FULL
                    let d = self.leave("room full");
                    self.retry_frame = u64::MAX;
                    return Some(d);
                }
                _ => {}
            }
        } else if self.is_match && port == 14 && p.len() >= 8 {
            let t = u16::from_le_bytes([p[0], p[1]]);
            let value = u32::from_le_bytes([p[4], p[5], p[6], p[7]]);
            if t == 0 && value == 1 {
                self.c.p14_begin += 1;
                self.ack_pending = true;
            } else if t == 1 {
                self.c.p14_setup += 1;
            } else if t == 0 && value == 0 {
                self.c.p14_end += 1;
            }
        }
        None
    }

    fn mb_message(&mut self) -> [u8; 8] {
        let mut m = [0u8; 8];
        match self.mb {
            Mb::Fresh => {} // all zero (sent before the first poll is answered)
            Mb::Request => {
                m[0] = 7;
                m[1] = self.piece as u8;
                m[2..8].copy_from_slice(&self.req[6 * self.piece..6 * self.piece + 6]);
                self.piece = (self.piece + 1) % 5;
            }
            Mb::Accept => {
                m = self.last;
                m[0] = 8;
            }
            Mb::Done => {
                m = self.last;
                m[0] = 10;
            }
            Mb::Boot => {
                m = self.last;
                m[0] = 11;
                self.leave_after_reply = true;
            }
        }
        self.last = m;
        m
    }

    /// The reply frame to a round (party.cpp send_round): the MB message in
    /// the lobby, the port-14 ack once in the match, else nothing.
    fn reply_frame(&mut self) -> Vec<u8> {
        let mut f = Vec::new();
        if !self.is_match {
            let m = self.mb_message();
            f.extend_from_slice(&0x8104u16.to_le_bytes()); // VSync bit + port 1 + 4 halfwords
            f.extend_from_slice(&m);
        } else if self.ack_pending {
            self.ack_pending = false;
            self.c.acks += 1;
            // port 14 is sequential: 8 bytes + a sequence number
            f.extend_from_slice(&0x8E04u16.to_le_bytes());
            f.extend_from_slice(&[0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00]);
            f.extend_from_slice(&(self.p14_seq & 0x7FFF).to_le_bytes());
            self.p14_seq = self.p14_seq.wrapping_add(1);
        }
        f
    }
}

/// What a round made a virtual station do.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct RoundOut {
    /// Its WM_REPLY packets (None: it does not answer this round).
    pub reply: Option<Vec<WmPacket>>,
    /// It left (kick, room full, booted after this reply).
    pub leave: Option<Disassoc>,
}

/// The virtual stations of one relay room and what Y1's PartyPeer kept about
/// the host's parent state.
#[derive(Clone, Debug, Default)]
pub struct PartyRoom {
    pub stations: Vec<VStation>,
    pub bss: u32,
    pub bss_started: bool,
    started_frame: u64,
    pub entry: bool,
    pub mp_started: bool,
    child_max: u16,
    lobby: bool,
    lobby_known: bool,
    assoc_due: u64,
    req_id: u16,
    frame: u64,
    last_frame: Option<u64>,
}

impl PartyRoom {
    /// Virtual stations in ascending slot (= the owners' key order).
    pub fn new(specs: &[VirtualSpec]) -> PartyRoom {
        let mut v: Vec<VStation> = specs.iter().cloned().map(VStation::new).collect();
        v.sort_by_key(|s| s.spec.slot);
        v.dedup_by_key(|s| s.spec.slot);
        PartyRoom {
            stations: v,
            ..Default::default()
        }
    }

    fn tick(&mut self, now: u64) {
        self.frame = now / crate::FRAME_US;
    }

    pub fn is_virtual(&self, slot: u8) -> bool {
        self.stations.iter().any(|s| s.spec.slot == slot)
    }

    pub fn station(&self, slot: u8) -> Option<&VStation> {
        self.stations.iter().find(|s| s.spec.slot == slot)
    }

    fn station_mut(&mut self, slot: u8) -> Option<&mut VStation> {
        self.stations.iter_mut().find(|s| s.spec.slot == slot)
    }

    /// The owner's virtual slots in key order.
    pub fn virtuals_of(&self, owner: u8) -> Vec<u8> {
        self.stations.iter().filter(|s| s.spec.owner_slot == owner).map(|s| s.spec.slot).collect()
    }

    /// (owner slot, key index) of a virtual slot.
    pub fn key_of(&self, slot: u8) -> Option<(u8, u8)> {
        let owner = self.station(slot)?.spec.owner_slot;
        let idx = self.virtuals_of(owner).iter().position(|s| *s == slot)?;
        Some((owner, idx as u8))
    }

    pub fn session_is_lobby(&self) -> bool {
        if self.lobby_known {
            self.lobby
        } else {
            self.child_max <= 16
        }
    }

    /// PARENT_STATE as the relay forwards it to the children (and LOST).
    pub fn on_parent_state(&mut self, now: u64, ps: &ParentState) {
        self.tick(now);
        match ps.state {
            parent_state::STARTED => {
                self.bss = ps.bss_epoch;
                self.bss_started = true;
                self.started_frame = self.frame;
                self.entry = ps.entry_open;
                self.mp_started = false;
                self.child_max = ps.child_max;
                self.lobby = false;
                self.lobby_known = false;
                for c in self.stations.iter_mut() {
                    // an older epoch's association is gone
                    c.st = St::Idle;
                }
                if self.entry {
                    self.assoc_due = self.frame + LOBBY_DELAY_FRAMES;
                }
            }
            parent_state::ENTRY => {
                if ps.bss_epoch != self.bss {
                    return;
                }
                if ps.entry_open && !self.entry {
                    self.assoc_due = self.assoc_due.max(self.frame + LOBBY_DELAY_FRAMES);
                }
                self.entry = ps.entry_open;
            }
            parent_state::MP_STARTED => {
                if ps.bss_epoch == self.bss {
                    self.mp_started = true;
                }
            }
            parent_state::MP_ENDED => {
                if ps.bss_epoch == self.bss {
                    self.mp_started = false;
                }
            }
            parent_state::ENDED | parent_state::RESET | parent_state::LOST => {
                if ps.bss_epoch != self.bss && ps.state != parent_state::LOST {
                    return;
                }
                let was_lobby = self.session_is_lobby();
                for c in self.stations.iter_mut() {
                    if !was_lobby || c.st != St::Idle {
                        // a match session ended (next room = MB again), or
                        // still in the MB lobby: not booted
                        c.mb_done = false;
                    }
                    c.st = St::Idle;
                }
                self.bss_started = false;
                self.entry = false;
                self.mp_started = false;
            }
            _ => {}
        }
    }

    /// The parent's beacon of the current BSS: WMParentParam.multiBootFlag.
    pub fn on_beacon(&mut self, b: &Beacon) {
        if b.bss_epoch == self.bss && b.pparam.len() >= 0x14 {
            self.lobby = u16::from_le_bytes([b.pparam[0x12], b.pparam[0x13]]) != 0;
            self.lobby_known = true;
        }
    }

    /// ASSOC_RESP for a virtual slot (the parent's, or the relay's refusal).
    /// True when the station is now associated.
    pub fn on_assoc_resp(&mut self, now: u64, r: &AssocResp) -> bool {
        self.tick(now);
        let frame = self.frame;
        let Some(c) = self.station_mut(r.child_slot) else {
            return false;
        };
        if c.req_id != r.req_id {
            return false;
        }
        if c.st == St::Requested && r.result == assoc_result::OK {
            c.st = St::Assoc;
            c.aid = r.aid;
            c.ae = r.assoc_epoch;
            c.bss = r.bss_epoch;
            c.rx_seq = [1; 16];
            c.ack_pending = false;
            c.leave_after_reply = false;
            c.p14_seq = 1;
            c.mb = Mb::Fresh;
            c.piece = 1;
            c.last = [0; 8];
            c.c.assocs += 1;
            return true;
        }
        if r.result != assoc_result::OK {
            if c.st != St::Idle {
                c.c.refused += 1;
            }
            c.st = St::Idle;
            c.retry_frame = frame + RETRY_FRAMES;
        }
        false
    }

    /// The parent's own DISASSOC of a virtual station.
    pub fn on_parent_disassoc(&mut self, now: u64, slot: u8, d: &Disassoc) {
        self.tick(now);
        let frame = self.frame;
        if let Some(c) = self.station_mut(slot) {
            if c.st == St::Idle || c.aid != d.aid || (d.assoc_epoch != 0 && d.assoc_epoch != c.ae) {
                return;
            }
            c.st = St::Idle;
            c.retry_frame = frame + RETRY_FRAMES;
            if !c.is_match {
                c.mb_done = false;
            }
        }
    }

    /// A WM_ROUND of the parent (as it sent it, before the relay's per-child
    /// filtering) for the virtual station in `slot`.
    pub fn on_round(&mut self, now: u64, slot: u8, r: &WmRound) -> RoundOut {
        self.tick(now);
        let frame = self.frame;
        let mut out = RoundOut::default();
        let Some(f) = r.pkts.first() else {
            return out;
        };
        let Some(c) = self.station_mut(slot) else {
            return out;
        };
        if c.st != St::Assoc || c.bss != r.bss_epoch || c.aid > MAX_AID || f.dest & (1u16 << c.aid) == 0 {
            return out;
        }
        if let Some(d) = c.handle_frame(&f.data, frame) {
            out.leave = Some(d); // kicked / room full: it left in this round
            return out;
        }
        let fr = c.reply_frame();
        let mut pkts = Vec::new();
        if !fr.is_empty() {
            pkts.push(WmPacket { dest: 1, port: 0, prio: 0, data: fr });
        }
        c.c.replies += 1;
        out.reply = Some(pkts);
        if c.leave_after_reply {
            // the MB child disconnects after its BOOTREQ answer; the host
            // counts a disconnect after SEND_COMPLETE as booted (§4.2)
            c.leave_after_reply = false;
            out.leave = Some(c.leave("booted from the MB lobby"));
            c.mb_done = true;
            c.booted_bss = c.bss;
        }
        out
    }

    /// Once per frame (party.cpp on_frame): at most one association request,
    /// from a station whose owner is ready (`owner_ok`).
    pub fn poll(&mut self, now: u64, owner_ok: impl Fn(u8) -> bool) -> Option<AssocReq> {
        self.tick(now);
        if self.last_frame == Some(self.frame) {
            return None;
        }
        self.last_frame = Some(self.frame);
        if !self.bss_started || !self.entry || self.frame < self.assoc_due {
            return None;
        }
        let lobby = self.session_is_lobby();
        let (frame, bss, started) = (self.frame, self.bss, self.started_frame);
        for i in 0..self.stations.len() {
            let c = &mut self.stations[i];
            if c.st != St::Idle || frame < c.retry_frame {
                continue;
            }
            if !owner_ok(c.spec.owner_slot) {
                continue;
            }
            if lobby && c.mb_done && c.booted_bss == bss {
                continue; // booted: wait for the match parent
            }
            if lobby && c.mb_done {
                c.mb_done = false; // a fresh room: MB again
            }
            if !lobby && !c.mb_done {
                continue; // cannot join a match it did not boot into
            }
            // the host accepts the re-association only in comm state 6; a
            // refused child retries after RETRY_FRAMES
            if !lobby && frame < started + MATCH_DELAY_FRAMES {
                continue;
            }
            c.is_match = !lobby;
            c.st = St::Requested;
            self.req_id = self.req_id.wrapping_add(1);
            c.req_id = self.req_id;
            let mut ssid = [0u8; SSID_LEN];
            if c.is_match {
                // the association's token bytes as set below
                // [13] = boot-param byte 0, [14] = 0 (no valid token: the host
                // stores token 0 and copies b0/b1 from its own entry)
                ssid[12] = 2;
            }
            let a = AssocReq {
                bss_epoch: bss,
                assoc_epoch: 0,
                req_id: c.req_id,
                child_slot: c.spec.slot,
                mac: c.mac,
                ssid,
            };
            self.assoc_due = frame + 1; // one association per frame
            return Some(a);
        }
        None
    }

    /// The owner's association ended (not as a statue): its associated
    /// virtual stations leave with it (a station that saw BOOTREQ counts as
    /// booted); a pending request is dropped. Returns their DISASSOCs.
    pub fn owner_left(&mut self, owner: u8) -> Vec<Disassoc> {
        let mut v = Vec::new();
        for c in self.stations.iter_mut().filter(|c| c.spec.owner_slot == owner) {
            match c.st {
                St::Assoc => {
                    let booted = !c.is_match && c.mb == Mb::Boot;
                    v.push(c.leave("its owner left"));
                    if booted {
                        c.mb_done = true;
                        c.booted_bss = c.bss;
                    } else if !c.is_match {
                        c.mb_done = false;
                    }
                }
                St::Requested => c.st = St::Idle,
                _ => {}
            }
        }
        v
    }

    pub fn set_statue(&mut self, slot: u8) {
        if let Some(c) = self.station_mut(slot) {
            c.st = St::Statue;
        }
    }

    /// The relay dropped the association of a virtual slot by itself (the
    /// parent's loss, the room closing).
    pub fn reset_station(&mut self, slot: u8) {
        if let Some(c) = self.station_mut(slot) {
            c.st = St::Idle;
        }
    }
}

/// V22 relay counters (in `RelayCounters::party`; absent from the stats
/// JSON while all are 0, so a relay without party prints what it did).
#[derive(Clone, Debug, Default, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct PartyCounters {
    pub rooms: u64,
    pub virtuals: u64,
    pub assoc_req: u64,
    pub assoc_ok: u64,
    pub assoc_refused: u64,
    pub replies: u64,
    pub left: u64,
    pub owner_left: u64,
    pub statues: u64,
    pub ds_driven: u64,
    pub inputs_rx: u64,
    pub inputs_not_owner: u64,
    pub inputs_stale: u64,
    pub nv_mismatch: u64,
    pub driven_fallback: u64,
}

impl PartyCounters {
    pub fn is_zero(&self) -> bool {
        *self == PartyCounters::default()
    }
}

/// Snapshot of a room's virtual stations (`RoomSnap::party`).
#[derive(Clone, Debug, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
pub struct PartySnap {
    pub slot: u8,
    pub owner_slot: u8,
    pub state: String,
    pub aid: Option<u8>,
    pub mb_done: bool,
    pub c: VCounters,
}

/// The relay's party state: one [`PartyRoom`] per relay room that has
/// virtual stations.
#[derive(Debug, Default)]
pub struct RelayParty {
    pub rooms: HashMap<u32, PartyRoom>,
}

fn st_name(s: St) -> &'static str {
    match s {
        St::Idle => "idle",
        St::Requested => "requested",
        St::Assoc => "assoc",
        St::Statue => "statue",
    }
}

// ------------------------------------------------------------------ relay glue

impl Relay {
    /// `RelayCmd::SetVirtuals`: the room's virtual stations (empty: none).
    /// Ignored while the party flag is off.
    pub fn set_virtuals(&mut self, now: u64, room: u32, specs: &[VirtualSpec]) {
        if !self.cfg.party || !self.rooms.contains_key(&room) {
            return;
        }
        let specs: Vec<VirtualSpec> = specs
            .iter()
            .filter(|s| s.slot <= MAX_SLOT && s.owner_slot <= MAX_SLOT && s.slot != s.owner_slot)
            .filter(|s| self.rooms[&room].slot_role[s.slot as usize].is_none())
            .filter(|s| self.rooms[&room].slot_role[s.owner_slot as usize].is_some())
            .cloned()
            .collect();
        if specs.is_empty() {
            self.party.rooms.remove(&room);
            return;
        }
        let pr = PartyRoom::new(&specs);
        self.counters.party.rooms += 1;
        self.counters.party.virtuals += pr.stations.len() as u64;
        let list: Vec<String> = pr.stations.iter().map(|s| format!("{}<-{}", s.spec.slot, s.spec.owner_slot)).collect();
        eprintln!("[relay] room {} party: virtual stations (slot<-owner) {}", room, list.join(" "));
        if self.cfg.evlog {
            let v: Vec<serde_json::Value> = pr
                .stations
                .iter()
                .map(|s| serde_json::json!({"slot": s.spec.slot, "owner": s.spec.owner_slot}))
                .collect();
            self.ev(now, room, "party_room", vec![("virtuals", v.into())]);
        }
        self.party.rooms.insert(room, pr);
    }

    /// The party room snapshot (tests, stats).
    pub fn party_room(&self, room: u32) -> Option<&PartyRoom> {
        self.party.rooms.get(&room)
    }

    pub(super) fn party_is_virtual(&self, room: u32, slot: u8) -> bool {
        self.party.rooms.get(&room).map_or(false, |p| p.is_virtual(slot))
    }

    pub(super) fn party_close_room(&mut self, room: u32) {
        self.party.rooms.remove(&room);
    }

    pub(super) fn party_snap(&self, room: u32) -> Vec<PartySnap> {
        let Some(p) = self.party.rooms.get(&room) else {
            return Vec::new();
        };
        let r = self.rooms.get(&room);
        p.stations
            .iter()
            .map(|s| PartySnap {
                slot: s.spec.slot,
                owner_slot: s.spec.owner_slot,
                state: st_name(s.st).into(),
                aid: r.and_then(|r| {
                    (1..=MAX_AID).find(|a| r.assoc[*a as usize].as_ref().map_or(false, |x| x.slot == s.spec.slot))
                }),
                mb_done: s.mb_done,
                c: s.c.clone(),
            })
            .collect()
    }

    /// PARENT_STATE (forwarded, or LOST) reaches the virtual stations too.
    pub(super) fn party_parent_state(&mut self, now: u64, room: u32, p: &ParentState) {
        if let Some(pr) = self.party.rooms.get_mut(&room) {
            pr.on_parent_state(now, p);
        }
    }

    pub(super) fn party_beacon(&mut self, room: u32, b: &Beacon) {
        if let Some(pr) = self.party.rooms.get_mut(&room) {
            pr.on_beacon(b);
        }
    }

    /// The relay refused a virtual station's request (STALE, TIMEOUT,
    /// NO_PARENT, REFUSED).
    pub(super) fn party_assoc_fail(&mut self, now: u64, room: u32, slot: u8, req_id: u16, bss: u32, result: u8) {
        let r = AssocResp {
            bss_epoch: bss,
            assoc_epoch: 0,
            req_id,
            child_slot: slot,
            result,
            aid: 0,
            parent_max: 0,
            child_max: 0,
        };
        if let Some(pr) = self.party.rooms.get_mut(&room) {
            self.counters.assoc_fail += 1;
            self.counters.party.assoc_refused += 1;
            pr.on_assoc_resp(now, &r);
        }
    }

    /// The parent's ASSOC_RESP for a virtual slot (its pending request was
    /// found and the bss matches): the association as for a real child, then
    /// the DataSharing late join as a member driven by its owner.
    pub(super) fn party_assoc_resp(&mut self, now: u64, psid: u64, room_id: u32, a: AssocResp) {
        let bss = self.rooms[&room_id].bss_epoch;
        if a.result != assoc_result::OK {
            self.counters.assoc_fail += 1;
            self.counters.party.assoc_refused += 1;
            if let Some(pr) = self.party.rooms.get_mut(&room_id) {
                pr.on_assoc_resp(now, &a);
            }
            return;
        }
        let ok = a.aid >= 1 && a.aid <= MAX_AID && self.rooms[&room_id].assoc[a.aid as usize].is_none();
        if !ok {
            self.violation(now, psid, "ASSOC_RESP aid invalid or in use");
            self.party_assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::REFUSED);
            self.disassoc_unclaimed_ok(now, psid, room_id, &a);
            return;
        }
        let applied = self.party.rooms.get_mut(&room_id).map_or(false, |pr| pr.on_assoc_resp(now, &a));
        if !applied {
            // the station gave the request up meanwhile: as an unclaimed OK
            self.counters.assoc_resp_unclaimed += 1;
            self.queue_r(
                now,
                psid,
                Record::Disassoc(Disassoc {
                    bss_epoch: a.bss_epoch,
                    assoc_epoch: a.assoc_epoch,
                    aid: a.aid,
                    origin: disassoc_origin::RELAY_TIMEOUT,
                    reason: 3,
                    child_slot: a.child_slot,
                }),
                0,
                true,
                now,
            );
            return;
        }
        {
            let room = self.rooms.get_mut(&room_id).unwrap();
            room.assoc[a.aid as usize] = Some(Assoc {
                slot: a.child_slot,
                assoc_epoch: a.assoc_epoch,
                rounds_out: 0,
                replies_in: 0,
                last_round_out: 0,
                last_reply_round: 0,
                statue: false,
            });
            room.slot_aid[a.child_slot as usize] = Some(a.aid);
        }
        self.counters.assoc_ok += 1;
        self.counters.party.assoc_ok += 1;
        self.log(|| format!("room {} party: virtual slot {} associated as aid {}", room_id, a.child_slot, a.aid));
        self.party_ds_join_virtual(now, room_id, a.child_slot, a.aid);
    }

    /// The owner aid of a virtual slot's owner in this room (NO_AID when the
    /// owner has no association), its key index and its virtual count.
    fn party_owner_aid(&self, room_id: u32, vslot: u8) -> Option<(u8, u8, u8)> {
        let pr = self.party.rooms.get(&room_id)?;
        let (owner, idx) = pr.key_of(vslot)?;
        let nv = pr.virtuals_of(owner).len() as u8;
        let room = self.rooms.get(&room_id)?;
        let oaid = if room.slot_role[owner as usize] == Some(role::PARENT) {
            0
        } else {
            room.slot_aid[owner as usize].unwrap_or(NO_AID)
        };
        Some((oaid, idx, nv))
    }

    /// A virtual station associated while DataSharing runs: late join,
    /// driven by its owner (no session, no DS_OPEN of its own).
    fn party_ds_join_virtual(&mut self, now: u64, room_id: u32, vslot: u8, aid: u8) {
        let Some((oaid, idx, nv)) = self.party_owner_aid(room_id, vslot) else {
            return;
        };
        let res = {
            let room = self.rooms.get_mut(&room_id).unwrap();
            let Some(ds) = room.ds.as_mut() else {
                return;
            };
            if ds.aid_bitmap & (1 << aid) == 0 || ds.seq.is_halted() {
                return;
            }
            match ds.seq.join(aid) {
                Ok(_) => {
                    if oaid != NO_AID {
                        ds.seq.set_party_owner(oaid, nv);
                    }
                    let r = ds.seq.set_driven(aid, oaid, idx);
                    if let Ok(sets) = &r {
                        for set in sets {
                            push_ring(ds, set, now);
                        }
                    }
                    Some(r)
                }
                Err(_) => None,
            }
        };
        match res {
            Some(Ok(sets)) => {
                self.counters.ds_late_joins += 1;
                self.counters.party.ds_driven += 1;
                self.counters.ds_sets_composed += sets.len() as u64;
                self.party_scan_all(room_id);
            }
            Some(Err(e)) => {
                // not a BLT2 record: the member stays, and halts the session
                // the first time it would be due (never a partial set)
                self.counters.party.driven_fallback += 1;
                eprintln!("[relay] room {} party: virtual slot {} (aid {}) cannot be driven ({:?})", room_id, vslot, aid, e);
                if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
                    ds.seq.leave(aid);
                }
            }
            None => {}
        }
    }

    fn party_scan_all(&mut self, room_id: u32) {
        let sids = self.rooms[&room_id].sessions();
        for x in sids {
            if let Some(sd) = self.sessions.get_mut(&x).and_then(|s| s.ds.as_mut()) {
                sd.scan_needed = true;
            }
        }
    }

    /// DS_OPEN of the parent: the virtual stations associated now are
    /// members from the open, driven by their owners. Returns their aids
    /// (for the sequencer's initial members).
    pub(super) fn party_ds_open_members(&self, room_id: u32, bitmap: u16) -> Vec<u8> {
        let Some(pr) = self.party.rooms.get(&room_id) else {
            return Vec::new();
        };
        let room = &self.rooms[&room_id];
        pr.stations
            .iter()
            .filter_map(|s| room.slot_aid[s.spec.slot as usize])
            .filter(|a| bitmap & (1 << a) != 0)
            .filter(|a| room.assoc[*a as usize].as_ref().map_or(false, |x| !x.statue))
            .collect()
    }

    /// After the sequencer opened: register the owners, drive the virtual
    /// members. Returns the sets this composed (none in practice).
    pub(super) fn party_ds_opened(&mut self, room_id: u32, virtual_aids: &[u8]) -> Vec<dsseq::ComposedSet> {
        let Some(pr) = self.party.rooms.get(&room_id) else {
            return Vec::new();
        };
        let mut owners: Vec<(u8, u8)> = Vec::new();
        {
            let room = &self.rooms[&room_id];
            for s in &pr.stations {
                let o = s.spec.owner_slot;
                let oaid = if room.slot_role[o as usize] == Some(role::PARENT) { Some(0) } else { room.slot_aid[o as usize] };
                if let Some(a) = oaid {
                    if !owners.iter().any(|x| x.0 == a) {
                        owners.push((a, pr.virtuals_of(o).len() as u8));
                    }
                }
            }
        }
        let drive: Vec<(u8, u8, u8)> = {
            let room = &self.rooms[&room_id];
            virtual_aids
                .iter()
                .filter_map(|a| room.assoc[*a as usize].as_ref().map(|x| (*a, x.slot)))
                .filter_map(|(a, slot)| self.party_owner_aid(room_id, slot).map(|(o, i, _)| (a, o, i)))
                .collect()
        };
        let mut out = Vec::new();
        let mut fallback = 0;
        let mut driven = 0;
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            for (a, nv) in owners {
                ds.seq.set_party_owner(a, nv);
            }
            for (a, o, i) in drive {
                match ds.seq.set_driven(a, o, i) {
                    Ok(sets) => {
                        driven += 1;
                        out.extend(sets);
                    }
                    Err(_) => {
                        fallback += 1;
                        ds.seq.leave(a);
                    }
                }
            }
        }
        self.counters.party.ds_driven += driven;
        self.counters.party.driven_fallback += fallback;
        out
    }

    /// A late-joining real station that owns virtual stations: its keys are
    /// taken from now on.
    pub(super) fn party_ds_join_owner(&mut self, room_id: u32, aid: u8, slot: u8) {
        let nv = self.party.rooms.get(&room_id).map_or(0, |p| p.virtuals_of(slot).len() as u8);
        if nv == 0 {
            return;
        }
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            ds.seq.set_party_owner(aid, nv);
        }
    }

    /// PARTY_INPUT from session `sid`.
    pub(super) fn party_input(&mut self, now: u64, sid: u64, p: PartyInput) {
        let (room_id, slot) = {
            let s = &self.sessions[&sid];
            (s.room, s.slot)
        };
        let nv = self.party.rooms.get(&room_id).map_or(0, |pr| pr.virtuals_of(slot).len() as u8);
        if nv == 0 {
            self.counters.party.inputs_not_owner += 1;
            return;
        }
        if p.nv != nv {
            self.counters.party.nv_mismatch += 1;
            if self.counters.party.nv_mismatch <= 4 {
                eprintln!("[relay] room {} party: slot {} PARTY_INPUT nv {} (owner of {}): dropped", room_id, slot, p.nv, nv);
            }
            return;
        }
        let aid = match (self.rooms.get(&room_id).and_then(|r| r.ds.as_ref()), self.sessions[&sid].ds.as_ref()) {
            (Some(ds), Some(sd)) if ds.epoch == p.ds_epoch && sd.epoch == p.ds_epoch => sd.aid,
            _ => {
                self.counters.party.inputs_stale += 1;
                return;
            }
        };
        self.counters.party.inputs_rx += p.count as u64;
        let _ = now;
        if let Some(ds) = self.rooms.get_mut(&room_id).and_then(|r| r.ds.as_mut()) {
            let _ = ds.seq.add_party_keys(aid, p.first_i as u64, p.nv, &p.keys);
        }
    }

    /// The parent's own DISASSOC of a virtual slot (after the cleanup).
    pub(super) fn party_parent_disassoc(&mut self, now: u64, room_id: u32, slot: u8, d: &Disassoc) {
        if let Some(pr) = self.party.rooms.get_mut(&room_id) {
            pr.on_parent_disassoc(now, slot, d);
        }
    }

    /// Rounds for the virtual stations of `room_id` (aids `targets`, not
    /// statues): their replies go to the parent at once (the K1 ghost path),
    /// then the DISASSOCs of those that left.
    pub(super) fn party_round(&mut self, now: u64, psid: u64, room_id: u32, r: &WmRound, targets: &[(u8, u32, u8)]) {
        let mut leaves: Vec<(u8, Disassoc)> = Vec::new();
        for &(aid, ae, slot) in targets {
            let out = match self.party.rooms.get_mut(&room_id) {
                Some(pr) => pr.on_round(now, slot, r),
                None => return,
            };
            if let Some(pkts) = out.reply {
                if let Some(a) = self.rooms.get_mut(&room_id).and_then(|room| room.assoc[aid as usize].as_mut()) {
                    a.rounds_out += 1;
                    a.replies_in += 1;
                    a.last_round_out = a.last_round_out.max(r.round);
                    a.last_reply_round = r.round;
                }
                self.counters.party.replies += 1;
                let tag = ((aid as u64) << 32) | ae as u64;
                self.queue_r(
                    now,
                    psid,
                    Record::WmReply(WmReply { bss_epoch: r.bss_epoch, assoc_epoch: ae, round: r.round, aid, pkts }),
                    tag,
                    false,
                    now,
                );
            }
            if let Some(d) = out.leave {
                leaves.push((slot, d));
            }
        }
        for (slot, d) in leaves {
            self.counters.party.left += 1;
            self.on_child_disassoc(now, room_id, slot, d);
        }
    }

    /// The real station in `slot` lost its association (`statue`: as a K1
    /// statue). Its virtual stations go with it: statues in the same step,
    /// else a native DISASSOC each.
    pub(super) fn party_owner_gone(&mut self, now: u64, room_id: u32, slot: u8, origin: u8, statue: bool) {
        let vs = match self.party.rooms.get(&room_id) {
            Some(pr) if !pr.virtuals_of(slot).is_empty() => pr.virtuals_of(slot),
            _ => return,
        };
        self.counters.party.owner_left += 1;
        let mut statues = Vec::new();
        if statue {
            for v in &vs {
                let room = self.rooms.get_mut(&room_id).unwrap();
                let Some(aid) = room.slot_aid[*v as usize] else {
                    continue;
                };
                let st = room.ds.as_ref().map_or(false, |d| d.seq.is_statue(aid));
                if !st {
                    continue;
                }
                room.pending.retain(|p| p.child_slot != *v);
                room.slot_aid[*v as usize] = None;
                if let Some(a) = room.assoc[aid as usize].as_mut() {
                    a.statue = true;
                }
                statues.push(*v);
                self.counters.k1_statues += 1;
                self.counters.party.statues += 1;
                if let Some(pr) = self.party.rooms.get_mut(&room_id) {
                    pr.set_statue(*v);
                }
            }
            eprintln!("[relay] room {} party: owner slot {} is a statue, with its virtual stations {:?}", room_id, slot, statues);
        }
        // the rest leave natively (outside a match, K1 off, or not a member)
        let leaves = self.party.rooms.get_mut(&room_id).map(|pr| pr.owner_left(slot)).unwrap_or_default();
        if let Some(room) = self.rooms.get_mut(&room_id) {
            for v in &vs {
                if !statues.contains(v) {
                    room.pending.retain(|p| p.child_slot != *v);
                }
            }
        }
        let left: Vec<u8> = leaves.iter().map(|d| d.child_slot).collect();
        for d in leaves {
            self.counters.party.left += 1;
            self.on_child_disassoc(now, room_id, d.child_slot, d);
        }
        if !left.is_empty() {
            eprintln!(
                "[relay] room {} party: owner slot {} gone (origin {}): virtual stations {:?} leave",
                room_id, slot, origin, left
            );
        }
        if self.cfg.evlog && (!statues.is_empty() || !left.is_empty()) {
            let f = vec![
                ("slot", slot.into()),
                ("statues", statues.into()),
                ("left", left.into()),
                ("origin", super::origin_name(origin).into()),
            ];
            self.ev(now, room_id, "party_owner_gone", f);
        }
    }

    /// Timers: once per frame each room's virtual stations may request an
    /// association through the broker (when their owner is ready).
    pub(super) fn party_poll(&mut self, now: u64) {
        let ids: Vec<u32> = self.party.rooms.keys().copied().collect();
        for room_id in ids {
            let Some(room) = self.rooms.get(&room_id) else {
                continue;
            };
            let mut ready = [false; 8];
            for s in 0..8usize {
                ready[s] = match room.slot_role[s] {
                    Some(role::PARENT) => room.slot_session[s].is_some(),
                    Some(_) => room.slot_session[s].is_some() && room.slot_aid[s].is_some(),
                    None => false,
                };
            }
            let req = self.party.rooms.get_mut(&room_id).and_then(|pr| pr.poll(now, |o| ready[o as usize & 7]));
            if let Some(a) = req {
                self.counters.party.assoc_req += 1;
                let slot = a.child_slot;
                self.on_assoc_req(now, room_id, slot, AssocReq { child_slot: NO_SLOT, ..a });
            }
        }
    }

    /// STATS entries of the virtual stations: their aid, the owner's state.
    pub(super) fn party_stats_entries(&self, room_id: u32, entries: &mut Vec<StatsEntry>) {
        let Some(pr) = self.party.rooms.get(&room_id) else {
            return;
        };
        let Some(room) = self.rooms.get(&room_id) else {
            return;
        };
        for s in &pr.stations {
            let owner = room.slot_session[s.spec.owner_slot as usize].and_then(|sid| self.sessions.get(&sid));
            let Some(o) = owner else {
                continue;
            };
            entries.push(StatsEntry {
                slot: s.spec.slot,
                aid: room.slot_aid[s.spec.slot as usize].unwrap_or(NO_AID),
                flags: o.stalled as u8,
                rtt_us: o.link.rtt.srtt_us().min(u32::MAX as u64) as u32,
            });
        }
    }
}
