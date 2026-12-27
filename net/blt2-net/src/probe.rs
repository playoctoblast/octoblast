//! Fake stations for `netprobe` and tests: one parent and up to 7 children
//! that go through HELLO, beacon/scan, association, gated MP rounds (the
//! game lobby) and DataSharing (the match), and check everything they
//! receive.
//!
//! Checks (all must be 0 for the M1 gate):
//! - R lane, application level: every WM_ROUND a child should get arrives
//!   exactly once and in order (`r_loss`, `r_reorder`, `r_dup`), with the
//!   exact packets addressed to it and intact contents (`r_corrupt`,
//!   `r_misrouted`); the same for WM_REPLY at the parent.
//! - F lane: the set consumed by each Step is exactly the previous one + 1
//!   within a DataSharing session and K (from DS_OPEN) for its first Step,
//!   checked against the station's own record of what it consumed, not the
//!   client's buffer (`f_gap`); after the drain every composed set reached
//!   every member (`f_missing_at_end`) and no station lost its DataSharing
//!   session (`ds_lost`).
//! - DataSharing invariants seen by stations: in set m every slot carries
//!   an input produced after consuming set m - L (I1, `i1`), each station's
//!   inputs appear exactly once and consecutively (I3, `i3`), a member that
//!   appeared is in every later set (I2, `i2`); set hashes are compared
//!   across stations afterwards (I4).
//! - Unexpected disassociation or parent loss (`unexpected_disassoc`).
//! - K1 (`kill_slot`, blt2-2.0/docs/WP4_K1.md): the station in `kill_slot`
//!   goes dead at `kill_secs` (netprobe stops driving it); every other
//!   station must then see that aid's slot carry the relay's statue record
//!   (`dsseq::k1_statue_record` of the parent's record of the same set) in
//!   every later set (`k1_bad` otherwise), with no DISASSOC/DS_CLOSE; the
//!   parent skips a STALLED child in its round gate (as layer A does) and
//!   accepts the relay's empty replies for it.
//! - V3-HOSTMIG F2 (`kill_slot` = 0, the parent): the parent goes dead; the
//!   relay must make it a host statue: every child then sees aid 0 carry
//!   `dsseq::host_statue_record` of the lead's record of the same set (the
//!   lowest live aid; flag2 = the member set | 1) in every later set
//!   (`k1_bad` otherwise), gets the relay's empty WM_ROUNDs (no packets) in
//!   order after the parent's last real round, and no DISASSOC / DS_CLOSE /
//!   PARENT_STATE LOST.

use std::collections::{BTreeMap, HashMap, VecDeque};

use crate::client::{Client, ClientConfig, ClientEvent};
use crate::dsseq::{host_statue_record, k1_statue_record, set_hash};
use crate::proto::crypto::Ticket;
use crate::proto::wire::*;
use crate::rng::Rng;

#[derive(Clone, Debug)]
pub struct ProbeConfig {
    pub stations: usize,
    pub frame_us: u64,
    pub lobby_secs: f64,
    /// Generation stops at this time (rounds and Steps); then drain.
    pub run_secs: f64,
    pub w: u32,
    pub rounds_per_frame_lobby: u32,
    pub rounds_per_frame_match: u32,
    pub data_len: u16,
    pub late_join_slot: Option<u8>,
    pub late_join_secs: f64,
    pub start_delay_frames_max: u32,
    pub seed: u64,
    pub parent_max: u16,
    pub child_max: u16,
    /// K1: this station goes dead at `kill_secs` (statue expected).
    pub kill_slot: Option<u8>,
    pub kill_secs: f64,
}

impl Default for ProbeConfig {
    fn default() -> Self {
        ProbeConfig {
            stations: 8,
            frame_us: crate::FRAME_US,
            lobby_secs: 10.0,
            run_secs: 60.0,
            w: 1,
            rounds_per_frame_lobby: 4,
            rounds_per_frame_match: 1,
            data_len: 32,
            late_join_slot: None,
            late_join_secs: 0.0,
            start_delay_frames_max: 20,
            seed: 1,
            parent_max: 512,
            child_max: 48,
            kill_slot: None,
            kill_secs: 0.0,
        }
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct Checks {
    pub r_loss: u64,
    pub r_reorder: u64,
    pub r_dup: u64,
    pub r_corrupt: u64,
    pub r_misrouted: u64,
    pub f_gap: u64,
    pub f_missing_at_end: u64,
    /// A station that opened DataSharing had no DataSharing state at the
    /// end (halted or closed during the run).
    pub ds_lost: u64,
    pub i1: u64,
    pub i2: u64,
    pub i3: u64,
    pub lag_mismatch: u64,
    pub unexpected_disassoc: u64,
    pub rejected: u64,
    /// K1: a statue slot whose record is not the recipe, or a statue that
    /// turned back into a live record.
    pub k1_bad: u64,
}

impl Checks {
    pub fn add(&mut self, o: &Checks) {
        self.r_loss += o.r_loss;
        self.r_reorder += o.r_reorder;
        self.r_dup += o.r_dup;
        self.r_corrupt += o.r_corrupt;
        self.r_misrouted += o.r_misrouted;
        self.f_gap += o.f_gap;
        self.f_missing_at_end += o.f_missing_at_end;
        self.ds_lost += o.ds_lost;
        self.i1 += o.i1;
        self.i2 += o.i2;
        self.i3 += o.i3;
        self.lag_mismatch += o.lag_mismatch;
        self.unexpected_disassoc += o.unexpected_disassoc;
        self.rejected += o.rejected;
        self.k1_bad += o.k1_bad;
    }
    pub fn failures(&self) -> u64 {
        self.r_loss
            + self.r_reorder
            + self.r_dup
            + self.r_corrupt
            + self.r_misrouted
            + self.f_gap
            + self.f_missing_at_end
            + self.ds_lost
            + self.i1
            + self.i2
            + self.i3
            + self.lag_mismatch
            + self.unexpected_disassoc
            + self.rejected
            + self.k1_bad
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
pub struct Metrics {
    pub frames: u64,
    pub ds_frames: u64,
    pub ticks: u64,
    pub stall_frames: u64,
    /// Stall run lengths in frames: [1, 2, 3-5, 6-10, 11-30, 31-60, 61+].
    pub stall_hist: [u64; 7],
    pub longest_stall: u64,
    pub rounds_sent: u64,
    pub rounds_rx: u64,
    pub replies_sent: u64,
    pub replies_rx: u64,
    pub sets_consumed: u64,
    pub inputs_sent: u64,
    pub beacons_rx: u64,
    pub assoc_attempts: u64,
    pub member_events: u64,
    pub l: u32,
    pub k: u64,
    pub j: u64,
    pub assoc_at_ms: u64,
    pub ds_open_at_ms: u64,
    /// K1: statue slot records seen (of them with the touch released),
    /// empty replies the parent got for a statue, rounds a dead child never
    /// answered before its statue took over.
    #[serde(default)]
    pub k1_statue_slots: u64,
    #[serde(default)]
    pub k1_released: u64,
    #[serde(default)]
    pub k1_ghost_replies: u64,
    #[serde(default)]
    pub k1_gap_rounds: u64,
    /// V3-HOSTMIG F2: host statue records seen (of them released), the
    /// relay's empty rounds a child got
    #[serde(default)]
    pub hm_statue_records: u64,
    #[serde(default)]
    pub hm_released: u64,
    #[serde(default)]
    pub hm_phantom_rounds: u64,
    /// C-DOKUNMA: a late-fill relay's substitutes seen (`dsseq::late::
    /// late_substitute` of one of the member's own inputs: they stand for
    /// the next input and are not checked against I1 / I3), and real inputs
    /// whose keys (+0x08) differ only by the relay's carry of hidden presses
    #[serde(default)]
    pub late_substitutes: u64,
    #[serde(default)]
    pub late_carried: u64,
}

struct ChildView {
    slot: u8,
    assoc_epoch: u32,
    first_round: u32,
    next_reply: u32,
    /// K1 runs: the relay reported the child STALLED (skipped by the gate,
    /// as layer A skips it) / its replies are checked leniently.
    stalled: bool,
    lenient: bool,
}

struct ParentSide {
    bss_epoch: u32,
    beacon_version: u32,
    next_round: u32,
    children: [Option<ChildView>; 8],
    ds_epoch: u32,
    ds_open_sent: bool,
    last_beacon_frame: u64,
}

/// Packets of round `r` (deterministic; children can recompute them).
pub fn round_packets(seed: u64, r: u32) -> Vec<WmPacket> {
    let mut v = vec![WmPacket {
        dest: 0xFFFF,
        port: 1,
        prio: 1,
        data: gen_bytes(seed, ((r as u64) << 8) | 0, 6, 0, r),
    }];
    if r % 3 == 0 {
        let aid = 1 + (r / 3) % 7;
        let len = 32 + (r as usize % 200);
        v.push(WmPacket {
            dest: 1 << aid,
            port: 14,
            prio: 2,
            data: gen_bytes(seed, ((r as u64) << 8) | 1, len, 1, r),
        });
    }
    v
}

fn reply_packets(seed: u64, aid: u8, r: u32) -> Vec<WmPacket> {
    let len = 6 + ((r as usize + aid as usize) % 30);
    vec![WmPacket {
        dest: 0x0001,
        port: 1,
        prio: 1,
        data: gen_bytes(seed ^ 0xA1D, ((r as u64) << 8) | aid as u64, len, aid, r),
    }]
}

fn gen_bytes(seed: u64, label: u64, len: usize, tag: u8, r: u32) -> Vec<u8> {
    let mut rng = Rng::derive(seed, label);
    let mut v = vec![0u8; len];
    rng.fill(&mut v);
    if len >= 5 {
        v[0] = tag;
        v[1..5].copy_from_slice(&r.to_le_bytes());
    }
    v
}

/// Station input: [aid][i u32][consumed set n u32][pseudo-random].
pub fn make_input(seed: u64, aid: u8, i: u64, consumed: u64, dl: usize) -> Vec<u8> {
    let mut v = gen_bytes(seed ^ 0x1290, ((aid as u64) << 48) | i, dl.max(9), 0, 0);
    v[0] = aid;
    v[1..5].copy_from_slice(&(i as u32).to_le_bytes());
    v[5..9].copy_from_slice(&(consumed as u32).to_le_bytes());
    v.truncate(dl);
    v
}

pub struct Station {
    pub slot: u8,
    pub role: u8,
    pub client: Client,
    cfg: ProbeConfig,
    start_us: u64,
    next_frame_us: u64,
    frame_no: u64,
    rng: Rng,
    pub aid: Option<u8>,
    bss_epoch: u32,
    assoc_epoch: u32,
    req_id: u16,
    assoc_wait_until: u64,
    parent: Option<ParentSide>,
    child_next_round: Option<u32>,
    ds_start_frame: Option<u64>,
    ds_started: bool,
    ds_l: u32,
    ds_last_i: [Option<u64>; 8],
    /// C-DOKUNMA: per aid, `consumed - index` of its inputs (K of its DS
    /// session) and whether a late-fill substitute of it was seen
    ds_kdiff: [Option<u64>; 8],
    ds_subst_seen: u8,
    ds_seen: u16,
    /// K1: aids seen as statues in sets.
    k1_statues: u16,
    /// K1: netprobe stopped driving this station (it is the dead one).
    pub killed: bool,
    /// (ds_epoch, set index) the next Step must consume: K of the latest
    /// DS_OPEN, then the previous consumed index + 1.
    ds_expect: Option<(u32, u64)>,
    ds_opened: bool,
    stall_run: u64,
    pub stopped: bool,
    pub set_hashes: BTreeMap<u64, u64>,
    pub checks: Checks,
    pub metrics: Metrics,
    pub member_events: VecDeque<MemberEvent>,
}

impl Station {
    pub fn new(cfg: &ProbeConfig, slot: u8, ticket: Ticket, session_id: u64, wall_ms: u64, start_us: u64) -> Self {
        let role_ = if slot == 0 { role::PARENT } else { role::CHILD };
        let mut cc = ClientConfig::new(ticket, session_id, wall_ms);
        cc.mac = [0x00, 0x09, 0xBF, 0x10, 0x20, slot];
        cc.build_hash = *b"M1PROBE\0";
        let mut rng = Rng::derive(cfg.seed, 1000 + slot as u64);
        let phase = rng.below(cfg.frame_us);
        Station {
            slot,
            role: role_,
            client: Client::new(cc),
            cfg: cfg.clone(),
            start_us,
            next_frame_us: start_us + phase,
            frame_no: 0,
            rng,
            aid: if slot == 0 { Some(0) } else { None },
            bss_epoch: 0,
            assoc_epoch: 0,
            req_id: 0,
            assoc_wait_until: 0,
            parent: if slot == 0 {
                Some(ParentSide {
                    bss_epoch: 1,
                    beacon_version: 0,
                    next_round: 1,
                    children: Default::default(),
                    ds_epoch: 0,
                    ds_open_sent: false,
                    last_beacon_frame: 0,
                })
            } else {
                None
            },
            child_next_round: None,
            ds_start_frame: None,
            ds_started: false,
            ds_l: 0,
            ds_last_i: [None; 8],
            ds_kdiff: [None; 8],
            ds_subst_seen: 0,
            ds_seen: 0,
            k1_statues: 0,
            killed: false,
            ds_expect: None,
            ds_opened: false,
            stall_run: 0,
            stopped: false,
            set_hashes: BTreeMap::new(),
            checks: Checks::default(),
            metrics: Metrics::default(),
            member_events: VecDeque::new(),
        }
    }

    fn elapsed_s(&self, now: u64) -> f64 {
        now.saturating_sub(self.start_us) as f64 / 1e6
    }

    pub fn next_wakeup(&self, now: u64) -> u64 {
        self.next_frame_us.min(self.client.next_deadline(now))
    }

    pub fn on_datagram(&mut self, now: u64, d: &[u8]) {
        self.client.on_datagram(now, d);
        for ev in self.client.take_events() {
            self.on_event(now, ev);
        }
    }

    fn on_event(&mut self, now: u64, ev: ClientEvent) {
        match ev {
            ClientEvent::Welcome(_) => {
                if let Some(p) = self.parent.as_ref() {
                    let st = ParentState {
                        bss_epoch: p.bss_epoch,
                        state: parent_state::STARTED,
                        entry_open: true,
                        max_entry: 7,
                        parent_max: self.cfg.parent_max,
                        child_max: self.cfg.child_max,
                        mac: self.client.cfg.mac,
                    };
                    self.client.send_r(&Record::ParentState(st), true);
                    self.bss_epoch = p.bss_epoch;
                }
            }
            ClientEvent::Rejected(_) | ClientEvent::Bye(_) => self.checks.rejected += 1,
            ClientEvent::Beacon(b) => {
                self.metrics.beacons_rx += 1;
                if self.role == role::CHILD && b.flags & 2 != 0 && b.bss_epoch >= self.bss_epoch {
                    self.bss_epoch = b.bss_epoch;
                }
            }
            ClientEvent::R(r) => self.on_r(now, r),
            ClientEvent::Stats(_) | ClientEvent::EchoReply(_) => {}
        }
    }

    fn on_r(&mut self, now: u64, r: Record) {
        match r {
            Record::AssocReq(a) if self.role == role::PARENT => {
                let p = self.parent.as_mut().unwrap();
                let mut resp = AssocResp {
                    bss_epoch: a.bss_epoch,
                    assoc_epoch: a.assoc_epoch,
                    req_id: a.req_id,
                    child_slot: a.child_slot,
                    result: assoc_result::OVER_MAX,
                    aid: 0,
                    parent_max: self.cfg.parent_max,
                    child_max: self.cfg.child_max,
                };
                // same slot already associated: drop the old view first
                for c in p.children.iter_mut() {
                    if c.as_ref().map_or(false, |c| c.slot == a.child_slot) {
                        *c = None;
                    }
                }
                if let Some(aid) = (1..=7u8).find(|x| p.children[*x as usize].is_none()) {
                    resp.result = assoc_result::OK;
                    resp.aid = aid;
                    p.children[aid as usize] = Some(ChildView {
                        slot: a.child_slot,
                        assoc_epoch: a.assoc_epoch,
                        first_round: p.next_round,
                        next_reply: p.next_round,
                        stalled: false,
                        lenient: false,
                    });
                }
                self.client.send_r(&Record::AssocResp(resp), true);
            }
            Record::AssocResp(a) if self.role == role::CHILD => {
                if a.result == assoc_result::OK {
                    self.aid = Some(a.aid);
                    self.assoc_epoch = a.assoc_epoch;
                    self.child_next_round = None;
                    self.metrics.assoc_at_ms = (self.elapsed_s(now) * 1000.0) as u64;
                } else {
                    self.assoc_wait_until = now + 500_000;
                }
            }
            Record::Disassoc(d) => {
                if self.role == role::PARENT {
                    if let Some(p) = self.parent.as_mut() {
                        if (d.aid as usize) < 8 {
                            p.children[d.aid as usize] = None;
                        }
                    }
                } else {
                    self.aid = None;
                }
                if !self.stopped {
                    self.checks.unexpected_disassoc += 1;
                }
            }
            Record::ParentState(p) if self.role == role::CHILD => {
                if p.state == parent_state::LOST || p.state == parent_state::RESET {
                    self.aid = None;
                    if p.state == parent_state::LOST {
                        // a new parent session may start its epochs over
                        self.bss_epoch = 0;
                    }
                    if !self.stopped {
                        self.checks.unexpected_disassoc += 1;
                    }
                }
            }
            Record::WmRound(rd) if self.role == role::CHILD => self.on_round(now, rd),
            Record::WmReply(rp) if self.role == role::PARENT => self.on_reply(now, rp),
            Record::DsOpen(o) => {
                self.ds_expect = Some((o.ds_epoch, o.k as u64));
                self.ds_opened = true;
                self.ds_l = o.l as u32;
                self.metrics.l = o.l as u32;
                self.metrics.k = o.k as u64;
                self.metrics.j = o.j as u64;
                self.metrics.ds_open_at_ms = (self.elapsed_s(now) * 1000.0) as u64;
                if o.j.wrapping_sub(o.k) != o.l as u32 {
                    self.checks.lag_mismatch += 1;
                }
                if self.role == role::PARENT {
                    self.ds_started = true;
                } else {
                    let d = self.rng.below(self.cfg.start_delay_frames_max as u64 + 1);
                    self.ds_start_frame = Some(self.frame_no + d);
                }
            }
            Record::DsClose(_) => {
                if !self.stopped {
                    self.checks.unexpected_disassoc += 1;
                }
                self.ds_started = false;
            }
            Record::MemberEvent(m) => {
                if self.role == role::PARENT && self.cfg.kill_slot.is_some() {
                    if let Some(p) = self.parent.as_mut() {
                        for c in p.children.iter_mut().flatten() {
                            if c.slot != m.slot {
                                continue;
                            }
                            match m.event {
                                member_event::STALLED => {
                                    c.stalled = true;
                                    c.lenient = true;
                                }
                                member_event::RESUMED => {
                                    c.stalled = false;
                                    c.next_reply = c.next_reply.max(p.next_round);
                                }
                                _ => {}
                            }
                        }
                    }
                }
                self.metrics.member_events += 1;
                self.member_events.push_back(m);
                if self.member_events.len() > 64 {
                    self.member_events.pop_front();
                }
            }
            _ => {}
        }
    }

    fn on_round(&mut self, _now: u64, rd: WmRound) {
        self.metrics.rounds_rx += 1;
        let Some(aid) = self.aid else {
            return;
        };
        if rd.assoc_epoch != self.assoc_epoch || rd.bss_epoch != self.bss_epoch {
            return; // stale epoch: dropped by design
        }
        match self.child_next_round {
            None => {}
            Some(exp) => {
                if rd.round < exp {
                    if rd.round + 1 == exp {
                        self.checks.r_dup += 1;
                    } else {
                        self.checks.r_reorder += 1;
                    }
                    return;
                } else if rd.round > exp {
                    self.checks.r_loss += (rd.round - exp) as u64;
                }
            }
        }
        self.child_next_round = Some(rd.round + 1);
        // V3-HOSTMIG: a host statue's round carries no packet (a real round
        // always has the broadcast one)
        let phantom = self.cfg.kill_slot == Some(0) && rd.pkts.is_empty();
        if phantom {
            self.metrics.hm_phantom_rounds += 1;
        }
        // exact packets addressed to us
        let expect: Vec<WmPacket> = round_packets(self.cfg.seed, rd.round)
            .into_iter()
            .filter(|p| p.dest & (1 << aid) != 0)
            .collect();
        if phantom {
        } else if rd.pkts.len() != expect.len() {
            self.checks.r_misrouted += 1;
        } else if rd.pkts != expect {
            self.checks.r_corrupt += 1;
        }
        // auto-reply (the ARM7 answers immediately)
        let reply = WmReply {
            bss_epoch: self.bss_epoch,
            assoc_epoch: self.assoc_epoch,
            round: rd.round,
            aid,
            pkts: reply_packets(self.cfg.seed, aid, rd.round),
        };
        if self.client.send_r(&Record::WmReply(reply), false) {
            self.metrics.replies_sent += 1;
        }
    }

    fn on_reply(&mut self, _now: u64, rp: WmReply) {
        self.metrics.replies_rx += 1;
        let p = self.parent.as_mut().unwrap();
        let Some(c) = p.children.get_mut(rp.aid as usize).and_then(|c| c.as_mut()) else {
            return;
        };
        if rp.assoc_epoch != c.assoc_epoch {
            return;
        }
        if c.lenient {
            // K1: a child that went silent; the relay answers for it once it
            // is a statue (empty replies, rounds after the statue began)
            if rp.pkts.is_empty() {
                self.metrics.k1_ghost_replies += 1;
            } else if rp.pkts != reply_packets(self.cfg.seed, rp.aid, rp.round) {
                self.checks.r_corrupt += 1;
            }
            if rp.round >= c.next_reply {
                self.metrics.k1_gap_rounds += (rp.round - c.next_reply) as u64;
            }
            c.next_reply = c.next_reply.max(rp.round + 1);
            return;
        }
        if rp.round < c.next_reply {
            if rp.round + 1 == c.next_reply {
                self.checks.r_dup += 1;
            } else {
                self.checks.r_reorder += 1;
            }
            return;
        }
        if rp.round > c.next_reply {
            self.checks.r_loss += (rp.round - c.next_reply) as u64;
        }
        c.next_reply = rp.round + 1;
        if rp.pkts != reply_packets(self.cfg.seed, rp.aid, rp.round) {
            self.checks.r_corrupt += 1;
        }
    }

    /// Run frame logic if due and return datagrams to send.
    pub fn tick(&mut self, now: u64) -> Vec<Vec<u8>> {
        while now >= self.next_frame_us {
            self.frame(now);
            self.next_frame_us += self.cfg.frame_us;
            self.frame_no += 1;
        }
        self.client.poll(now)
    }

    fn frame(&mut self, now: u64) {
        self.metrics.frames += 1;
        let t = self.elapsed_s(now);
        if t >= self.cfg.run_secs {
            self.stopped = true;
        }
        if !self.client.is_established() {
            return;
        }
        self.client.frame();
        if self.role == role::PARENT {
            self.parent_frame(now, t);
        } else {
            self.child_frame(now, t);
        }
        self.ds_frame(now);
    }

    fn parent_frame(&mut self, _now: u64, t: f64) {
        let frame_no = self.frame_no;
        let stopped = self.stopped;
        let cfg = self.cfg.clone();
        let p = self.parent.as_mut().unwrap();
        // beacon every 13 frames, new version every 60
        if frame_no >= p.last_beacon_frame + 13 || p.beacon_version == 0 {
            p.last_beacon_frame = frame_no;
            if p.beacon_version == 0 || frame_no % 60 == 0 {
                p.beacon_version += 1;
            }
            let mut ginfo = vec![0u8; 48];
            ginfo[0..4].copy_from_slice(&p.beacon_version.to_le_bytes());
            let b = Beacon {
                bss_epoch: p.bss_epoch,
                version: p.beacon_version,
                flags: 3,
                pparam: vec![0x11; 64],
                ginfo,
            };
            self.client.send_u(&Record::Beacon(b));
        }
        if stopped {
            return;
        }
        // DataSharing open
        let p = self.parent.as_mut().unwrap();
        let expected_children = cfg.stations - 1 - cfg.late_join_slot.map_or(0, |_| 1);
        let assoc_count = p.children.iter().flatten().count();
        if !p.ds_open_sent && t >= cfg.lobby_secs && (assoc_count >= expected_children || t >= cfg.lobby_secs + 30.0) {
            p.ds_open_sent = true;
            p.ds_epoch += 1;
            let bitmap: u16 = ((1u32 << cfg.stations) - 1) as u16;
            let d = DsOpen {
                ds_epoch: p.ds_epoch,
                bss_epoch: p.bss_epoch,
                port: 15,
                aid: 0,
                aid_bitmap: bitmap,
                data_len: cfg.data_len,
                l: 0,
                flags: 0,
                k: 0,
                j: 0,
            };
            self.client.send_r(&Record::DsOpen(d), true);
        }
        // gated rounds
        let p = self.parent.as_mut().unwrap();
        let per_frame = if p.ds_open_sent {
            cfg.rounds_per_frame_match
        } else {
            cfg.rounds_per_frame_lobby
        };
        let mut issued = 0;
        while issued < per_frame {
            let r = p.next_round;
            let w = cfg.w.max(1);
            let gate_open = p.children.iter().flatten().all(|c| {
                // child must have answered every round up to r - W (K1 runs:
                // a STALLED child is not waited for, as in layer A)
                c.stalled || r < c.first_round + w || c.next_reply + w > r
            });
            if !gate_open || self.client.link().r_unacked() >= 48 {
                break;
            }
            let rd = WmRound {
                bss_epoch: p.bss_epoch,
                assoc_epoch: 0,
                round: r,
                flags: 0,
                pkts: round_packets(cfg.seed, r),
            };
            if !self.client.send_r(&Record::WmRound(rd), false) {
                break;
            }
            p.next_round += 1;
            issued += 1;
            self.metrics.rounds_sent += 1;
        }
    }

    fn child_frame(&mut self, now: u64, t: f64) {
        if self.stopped || self.aid.is_some() {
            return;
        }
        if let Some(ls) = self.cfg.late_join_slot {
            if ls == self.slot && t < self.cfg.late_join_secs {
                return;
            }
        }
        if self.bss_epoch == 0 || now < self.assoc_wait_until {
            return;
        }
        self.req_id = self.req_id.wrapping_add(1);
        self.metrics.assoc_attempts += 1;
        let mut ssid = [0u8; SSID_LEN];
        ssid[0] = self.slot;
        let a = AssocReq {
            bss_epoch: self.bss_epoch,
            assoc_epoch: 0,
            req_id: self.req_id,
            child_slot: NO_SLOT,
            mac: self.client.cfg.mac,
            ssid,
        };
        self.client.send_r(&Record::AssocReq(a), true);
        self.assoc_wait_until = now + 12_000_000;
    }

    fn ds_frame(&mut self, _now: u64) {
        if !self.ds_started {
            if let Some(f) = self.ds_start_frame {
                if self.frame_no >= f && self.client.ds.is_some() {
                    self.ds_started = true;
                    let ds = self.client.ds.as_ref().unwrap();
                    let d = DsOpen {
                        ds_epoch: ds.epoch,
                        bss_epoch: self.bss_epoch,
                        port: ds.port,
                        aid: ds.aid,
                        aid_bitmap: ds.aid_bitmap,
                        data_len: ds.data_len,
                        l: 0,
                        flags: 0,
                        k: 0,
                        j: 0,
                    };
                    self.client.send_r(&Record::DsOpen(d), true);
                }
            }
        }
        if !self.ds_started || self.client.ds.is_none() {
            return;
        }
        if self.stopped {
            return;
        }
        self.metrics.ds_frames += 1;
        let (k, l, aid, dl) = {
            let d = self.client.ds.as_ref().unwrap();
            (d.k, d.l, d.aid, d.data_len as usize)
        };
        match self.client.ds_take_set() {
            Some(set) => {
                let n = set.n as u64;
                // independent of the client's buffer: what this station
                // consumed before (or K of its DS_OPEN) decides
                match self.ds_expect {
                    Some((e, want)) if e == set.ds_epoch && want == n => {}
                    _ => self.checks.f_gap += 1,
                }
                self.ds_expect = Some((set.ds_epoch, n + 1));
                self.verify_set(&set, l as u64);
                self.set_hashes.insert(n, set_hash(n, set.recv_bitmap, &set.data));
                self.metrics.sets_consumed += 1;
                self.metrics.ticks += 1;
                if self.stall_run > 0 {
                    let b = match self.stall_run {
                        1 => 0,
                        2 => 1,
                        3..=5 => 2,
                        6..=10 => 3,
                        11..=30 => 4,
                        31..=60 => 5,
                        _ => 6,
                    };
                    self.metrics.stall_hist[b] += 1;
                    self.metrics.longest_stall = self.metrics.longest_stall.max(self.stall_run);
                    self.stall_run = 0;
                }
                let i = n - k;
                let input = make_input(self.cfg.seed, aid, i, n, dl);
                if self.client.ds_push_input(input).is_some() {
                    self.metrics.inputs_sent += 1;
                }
            }
            None => {
                self.metrics.stall_frames += 1;
                self.stall_run += 1;
            }
        }
    }

    fn verify_set(&mut self, set: &DsSet, l: u64) {
        let m = set.n as u64;
        let dl = set.data_len as usize;
        // I2: once a member appeared it must be in every later set
        if self.ds_seen & !set.recv_bitmap != 0 {
            self.checks.i2 += 1;
        }
        // V3-HOSTMIG: the lead = the lowest child aid with a live record
        let hm_lead: Option<Vec<u8>> = if self.cfg.kill_slot == Some(0) {
            (1..8u8).find_map(|x| {
                let r = set.slot(x)?;
                if r.len() < 9 || r[0] != x {
                    return None;
                }
                let i = u32::from_le_bytes(r[1..5].try_into().unwrap()) as u64;
                let c = u32::from_le_bytes(r[5..9].try_into().unwrap()) as u64;
                (make_input(self.cfg.seed, x, i, c, dl) == r).then(|| r.to_vec())
            })
        } else {
            None
        };
        for a in 0..8u8 {
            let Some(slot) = set.slot(a) else {
                continue;
            };
            if a == 0 && self.cfg.kill_slot == Some(0) {
                if let Some(src) = hm_lead.as_ref() {
                    let f2 = (set.recv_bitmap as u8) | 1;
                    let rel = host_statue_record(src, true, f2);
                    let neu = host_statue_record(src, false, f2);
                    if slot == rel.as_slice() || slot == neu.as_slice() {
                        self.k1_statues |= 1;
                        self.metrics.hm_statue_records += 1;
                        if slot == rel.as_slice() {
                            self.metrics.hm_released += 1;
                        }
                        continue;
                    }
                }
                if self.k1_statues & 1 != 0 {
                    self.checks.k1_bad += 1;
                    continue;
                }
            }
            if self.cfg.kill_slot.map_or(false, |k| k != 0) && a != 0 {
                // K1: the statue's record is the recipe applied to the
                // parent's record of the same set
                let host = set.slot(0).map(|h| h.to_vec());
                if let Some(host) = host {
                    let rel = k1_statue_record(&host, true);
                    let neu = k1_statue_record(&host, false);
                    if slot == rel.as_slice() || slot == neu.as_slice() {
                        self.k1_statues |= 1 << a;
                        self.metrics.k1_statue_slots += 1;
                        if slot == rel.as_slice() {
                            self.metrics.k1_released += 1;
                        }
                        continue;
                    }
                }
                if self.k1_statues & (1 << a) != 0 {
                    self.checks.k1_bad += 1;
                    continue;
                }
            }
            if self.late_substitute_of(set, a, slot, dl) {
                // stands for the member's next input (the relay filled it)
                self.metrics.late_substitutes += 1;
                self.ds_subst_seen |= 1 << a;
                if let Some(prev) = self.ds_last_i[a as usize] {
                    self.ds_last_i[a as usize] = Some(prev + 1);
                }
                continue;
            }
            if slot.len() < 9 || slot[0] != a {
                self.checks.i3 += 1;
                continue;
            }
            let i = u32::from_le_bytes(slot[1..5].try_into().unwrap()) as u64;
            let consumed = u32::from_le_bytes(slot[5..9].try_into().unwrap()) as u64;
            if consumed + l != m {
                self.checks.i1 += 1;
            }
            self.ds_kdiff[a as usize] = consumed.checked_sub(i);
            let want = make_input(self.cfg.seed, a, i, consumed, dl);
            if want != slot {
                // after a substitute of this member the relay may carry a
                // hidden press into its keys (+0x08..+0x0A): only those may differ
                let carried = self.ds_subst_seen & (1 << a) != 0
                    && dl == crate::dsseq::K1_RECORD_LEN
                    && want[..8] == slot[..8]
                    && want[10..] == slot[10..];
                if carried {
                    self.metrics.late_carried += 1;
                } else {
                    self.checks.i3 += 1;
                }
            }
            match self.ds_last_i[a as usize] {
                Some(prev) if i != prev + 1 => self.checks.i3 += 1,
                _ => {}
            }
            self.ds_last_i[a as usize] = Some(i);
        }
        self.ds_seen |= set.recv_bitmap;
    }

    /// C-DOKUNMA: `slot` (aid `a`'s record in `set`) is a late-fill relay's
    /// substitute: `late_substitute` of the member's own input j (its index
    /// at +0x01, the same `consumed - index` as its real inputs) with the RNG
    /// word of a real record of the set, keys (+0x08) aside (the carry).
    fn late_substitute_of(&self, set: &DsSet, a: u8, slot: &[u8], dl: usize) -> bool {
        if dl != crate::dsseq::K1_RECORD_LEN || slot.len() != dl || slot[0] != a {
            return false;
        }
        let Some(kd) = self.ds_kdiff[a as usize] else {
            return false;
        };
        let j = u32::from_le_bytes(slot[1..5].try_into().unwrap()) as u64;
        let src = make_input(self.cfg.seed, a, j, j + kd, dl);
        (0..8u8).filter(|x| *x != a).filter_map(|x| set.slot(x)).filter(|r| r.len() >= 0x10).any(|seed| {
            let sub = crate::dsseq::late::late_substitute(&src, &seed[0x0C..0x10]);
            sub[..8] == slot[..8] && sub[10..] == slot[10..]
        })
    }

    /// End-of-run check: every set composed up to `newest` arrived.
    pub fn final_checks(&mut self, newest: Option<u64>) {
        if let (Some(ds), Some(nw)) = (self.client.ds.as_ref(), newest) {
            if ds.recv_next() <= nw {
                self.checks.f_missing_at_end += nw + 1 - ds.recv_next();
            }
        }
        if self.ds_opened && self.client.ds.is_none() {
            self.checks.ds_lost += 1;
        }
    }

    /// Rounds the parent issued last (for end-of-run R checks).
    pub fn parent_last_round(&self) -> Option<u32> {
        self.parent.as_ref().map(|p| p.next_round.saturating_sub(1))
    }

    /// For the parent: per child aid (slot, next_reply expected).
    pub fn parent_reply_state(&self) -> Vec<(u8, u8, u32, u32)> {
        let Some(p) = self.parent.as_ref() else {
            return Vec::new();
        };
        p.children
            .iter()
            .enumerate()
            .filter_map(|(a, c)| c.as_ref().map(|c| (a as u8, c.slot, c.first_round, c.next_reply)))
            .collect()
    }

    pub fn child_next_round(&self) -> Option<u32> {
        self.child_next_round
    }
}

#[derive(Clone, Debug, Default, serde::Serialize, serde::Deserialize)]
pub struct ProbeReport {
    pub checks: Checks,
    pub per_station: Vec<(u8, Metrics, Checks)>,
    pub set_hash_mismatches: u64,
    pub sets_compared: u64,
    pub common_sets: u64,
    pub r_end_missing: u64,
}

/// End-of-run evaluation over all stations (after the drain).
pub fn evaluate(stations: &mut [Station], newest: Option<u64>) -> ProbeReport {
    let mut rep = ProbeReport::default();
    for s in stations.iter_mut() {
        if !s.killed {
            s.final_checks(newest);
        }
    }
    // R lane completeness at the end: every child got every round, and the
    // parent every reply, up to the last round issued (V3-HOSTMIG: not when
    // the parent is the dead one; the relay's rounds took over)
    let last = stations.iter().filter(|s| !s.killed).find_map(|s| s.parent_last_round());
    if let Some(last) = last {
        let replies = stations[0].parent_reply_state();
        for (aid, slot, first, next_reply) in replies {
            if first <= last && next_reply != last + 1 {
                rep.r_end_missing += (last + 1).saturating_sub(next_reply) as u64;
            }
            if let Some(c) = stations.iter().find(|s| s.slot == slot && s.aid == Some(aid) && !s.killed) {
                if let Some(nr) = c.child_next_round() {
                    if nr != last + 1 {
                        rep.r_end_missing += (last + 1).saturating_sub(nr) as u64;
                    }
                }
            }
        }
    }
    // I4: identical set hashes everywhere
    let mut by_n: HashMap<u64, (u64, u32)> = HashMap::new();
    let mut mism = 0u64;
    let mut compared = 0u64;
    for s in stations.iter() {
        for (&n, &h) in &s.set_hashes {
            compared += 1;
            match by_n.get_mut(&n) {
                Some((hh, c)) => {
                    if *hh != h {
                        mism += 1;
                    }
                    *c += 1;
                }
                None => {
                    by_n.insert(n, (h, 1));
                }
            }
        }
    }
    rep.set_hash_mismatches = mism;
    rep.sets_compared = compared;
    rep.common_sets = by_n.values().filter(|(_, c)| *c as usize == stations.len()).count() as u64;
    for s in stations.iter() {
        // K1: the dead station's own view ends at its death
        if !s.killed {
            rep.checks.add(&s.checks);
        }
        rep.per_station.push((s.slot, s.metrics.clone(), s.checks.clone()));
    }
    rep
}
