//! Targeted relay scenarios (association broker, epochs, teardown,
//! liveness, DataSharing membership, bounds, sessions, path validation),
//! driven through real B2W/2 clients on a lossless in-memory wire.

use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LAdapt, LPolicy, Relay, RelayConfig, RelayEvent, REPLY_WINDOW};

const SECRET: &[u8] = b"scenario secret";

struct Net {
    relay: Relay,
    clients: Vec<Option<Client>>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    /// M6 fix: relay -> client only (the client's uplink still works)
    down_blocked: Vec<bool>,
    /// client -> relay delay (0 = same step); M5 fix round: a link with an
    /// RTT, so the relay records a usable lobby history for the automatic L
    up_delay_us: u64,
    uplink: std::collections::VecDeque<(u64, usize, Vec<u8>)>,
}

fn addr(i: usize, g: u16) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 9, 0, i as u8 + 1)), 20000 + g)
}

fn client(slot: u8, sid: u64, time: u64) -> Client {
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", slot), sid, time);
    c.mac = [0, 9, 0xBF, 0, 0, slot];
    Client::new(c)
}

impl Net {
    fn new(n: usize, cfg: RelayConfig) -> Net {
        let mut relay = Relay::new_seeded(cfg, 9);
        let members: Vec<(Ticket, u8, u8)> = (0..n as u8)
            .map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 }))
            .collect();
        relay.open_room(1, "SCN", &members, 600_000_000, true);
        let clients = (0..n as u8).map(|s| Some(client(s, 0x100 + s as u64, 10))).collect();
        let mut net = Net {
            relay,
            clients,
            addrs: (0..n).map(|i| addr(i, 0)).collect(),
            now: 1_000,
            events: vec![Vec::new(); n],
            blocked: vec![false; n],
            down_blocked: vec![false; n],
            up_delay_us: 0,
            uplink: std::collections::VecDeque::new(),
        };
        net.run(50_000);
        for c in net.clients.iter().flatten() {
            assert!(c.is_established());
        }
        net
    }

    fn cfg() -> RelayConfig {
        let mut c = RelayConfig::lan();
        c.strict = true;
        c.l_policy = LPolicy::Fixed(3);
        c
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            let blocked = self.blocked[i];
            if let Some(c) = self.clients[i].as_mut() {
                for d in c.poll(now) {
                    if !blocked {
                        if self.up_delay_us == 0 {
                            self.relay.on_datagram(now, self.addrs[i], &d);
                        } else {
                            self.uplink.push_back((now + self.up_delay_us, i, d));
                        }
                    }
                }
            }
        }
        while self.uplink.front().map_or(false, |x| x.0 <= now) {
            let (_, i, d) = self.uplink.pop_front().unwrap();
            if !self.blocked[i] {
                self.relay.on_datagram(now, self.addrs[i], &d);
            }
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
                if self.blocked[i] || self.down_blocked[i] {
                    continue;
                }
                if let Some(c) = self.clients[i].as_mut() {
                    c.on_datagram(now, &o.bytes);
                    let ev = c.take_events();
                    self.events[i].extend(ev);
                }
            }
        }
    }

    fn run(&mut self, us: u64) {
        let end = self.now + us;
        while self.now < end {
            self.step();
            self.now += 1_000;
        }
    }

    fn c(&mut self, i: usize) -> &mut Client {
        self.clients[i].as_mut().unwrap()
    }

    fn take(&mut self, i: usize) -> Vec<ClientEvent> {
        std::mem::take(&mut self.events[i])
    }

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        self.take(i)
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }

    fn start_parent(&mut self, bss: u32) {
        let st = ParentState {
            bss_epoch: bss,
            state: parent_state::STARTED,
            entry_open: true,
            max_entry: 7,
            parent_max: 512,
            child_max: 48,
            mac: [0; 6],
        };
        self.c(0).send_r(&Record::ParentState(st), true);
        self.run(5_000);
    }

    fn assoc_req(&mut self, i: usize, bss: u32, req_id: u16) {
        let a = AssocReq {
            bss_epoch: bss,
            assoc_epoch: 0,
            req_id,
            child_slot: NO_SLOT,
            mac: [0, 9, 0xBF, 0, 0, i as u8],
            ssid: [0; SSID_LEN],
        };
        self.c(i).send_r(&Record::AssocReq(a), true);
    }

    /// Parent answers every pending ASSOC_REQ with OK (aid = lowest free).
    fn parent_accept_all(&mut self, used: &mut Vec<u8>) -> Vec<AssocResp> {
        let reqs: Vec<AssocReq> = self
            .r_records(0)
            .into_iter()
            .filter_map(|r| match r {
                Record::AssocReq(a) => Some(a),
                _ => None,
            })
            .collect();
        let mut out = Vec::new();
        for a in reqs {
            let aid = (1..=7u8).find(|x| !used.contains(x)).unwrap();
            used.push(aid);
            let resp = AssocResp {
                bss_epoch: a.bss_epoch,
                assoc_epoch: a.assoc_epoch,
                req_id: a.req_id,
                child_slot: a.child_slot,
                result: assoc_result::OK,
                aid,
                parent_max: 512,
                child_max: 48,
            };
            self.c(0).send_r(&Record::AssocResp(resp.clone()), true);
            out.push(resp);
        }
        self.run(5_000);
        out
    }

    fn assoc_ok(&mut self, i: usize) -> Option<AssocResp> {
        self.r_records(i).into_iter().find_map(|r| match r {
            Record::AssocResp(a) if a.result == assoc_result::OK => Some(a),
            _ => None,
        })
    }
}

fn associate(net: &mut Net, kids: &[usize], bss: u32, used: &mut Vec<u8>) -> Vec<(u8, u32)> {
    for &k in kids {
        net.assoc_req(k, bss, 1);
    }
    net.run(5_000);
    net.parent_accept_all(used);
    kids.iter()
        .map(|&k| {
            let a = net.assoc_ok(k).expect("assoc ok");
            (a.aid, a.assoc_epoch)
        })
        .collect()
}

fn rounds_of(v: Vec<Record>) -> Vec<WmRound> {
    v.into_iter()
        .filter_map(|r| if let Record::WmRound(x) = r { Some(x) } else { None })
        .collect()
}

#[test]
fn assoc_held_until_parent_ready_then_forwarded() {
    let mut net = Net::new(3, Net::cfg());
    net.assoc_req(1, 5, 7);
    net.run(20_000);
    assert!(
        net.r_records(0).iter().all(|r| !matches!(r, Record::AssocReq(_))),
        "held while parent not started"
    );
    net.start_parent(5);
    let mut used = vec![];
    let resps = net.parent_accept_all(&mut used);
    assert_eq!(resps.len(), 1);
    assert_eq!(resps[0].child_slot, 1);
    assert!(resps[0].assoc_epoch >= 1);
    let a = net.assoc_ok(1).unwrap();
    assert_eq!(a.aid, 1);
    assert_eq!(net.relay.counters.assoc_held, 1);
}

#[test]
fn assoc_times_out_without_parent_start() {
    let mut cfg = Net::cfg();
    cfg.t_connect_us = 200_000;
    let mut net = Net::new(2, cfg);
    net.assoc_req(1, 3, 9);
    for _ in 0..20 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let r = net.r_records(1);
    assert!(
        r.iter().any(|x| matches!(x, Record::AssocResp(a) if a.result == assoc_result::TIMEOUT && a.req_id == 9)),
        "{:?}",
        r
    );
}

#[test]
fn rounds_reach_only_associated_children_with_their_packets() {
    let mut net = Net::new(4, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    let _ = net.take(3);
    let round = WmRound {
        bss_epoch: 1,
        assoc_epoch: 0,
        round: 77,
        flags: 0,
        pkts: vec![
            WmPacket { dest: 0xFFFF, port: 1, prio: 1, data: vec![1; 6] },
            WmPacket { dest: 1 << ids[1].0, port: 14, prio: 2, data: vec![2; 40] },
        ],
    };
    net.c(0).send_r(&Record::WmRound(round), false);
    net.run(10_000);
    let r1 = rounds_of(net.r_records(1));
    let r2 = rounds_of(net.r_records(2));
    let r3 = net.r_records(3);
    assert_eq!(r1.len(), 1);
    assert_eq!(r1[0].pkts.len(), 1, "child 1 gets only the broadcast packet");
    assert_eq!(r1[0].assoc_epoch, ids[0].1);
    assert_eq!(r2[0].pkts.len(), 2, "child 2 gets both");
    assert!(r3.iter().all(|r| !matches!(r, Record::WmRound(_))), "unassociated child gets no rounds");
    for ae in [ids[0].1 + 100, ids[0].1] {
        let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: 77, aid: ids[0].0, pkts: vec![] };
        net.c(1).send_r(&Record::WmReply(rep), false);
    }
    net.run(10_000);
    let replies: Vec<WmReply> = net
        .r_records(0)
        .into_iter()
        .filter_map(|r| if let Record::WmReply(x) = r { Some(x) } else { None })
        .collect();
    assert_eq!(replies.len(), 1, "stale assoc_epoch dropped, good one forwarded");
    assert_eq!(replies[0].assoc_epoch, ids[0].1);
    assert!(net.relay.counters.stale_epoch_drops >= 1);
}

#[test]
fn reset_with_two_children_deauths_and_new_epoch_reassociates() {
    let mut net = Net::new(3, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    let reset = ParentState {
        bss_epoch: 1,
        state: parent_state::RESET,
        entry_open: false,
        max_entry: 0,
        parent_max: 0,
        child_max: 0,
        mac: [0; 6],
    };
    net.c(0).send_r(&Record::ParentState(reset), true);
    net.run(10_000);
    for (k, (aid, ae)) in [(1usize, ids[0]), (2, ids[1])] {
        let r = net.r_records(k);
        let d = r
            .iter()
            .find_map(|x| if let Record::Disassoc(d) = x { Some(d.clone()) } else { None })
            .expect("deauth");
        assert_eq!((d.aid, d.assoc_epoch, d.reason, d.origin), (aid, ae, 3, disassoc_origin::PARENT));
        assert!(r.iter().any(|x| matches!(x, Record::ParentState(p) if p.state == parent_state::RESET)));
    }
    net.c(0).send_r(&Record::WmRound(WmRound { bss_epoch: 1, assoc_epoch: 0, round: 1, flags: 0, pkts: vec![] }), false);
    net.run(10_000);
    assert!(net.r_records(1).iter().all(|r| !matches!(r, Record::WmRound(_))), "old-epoch round dropped");
    net.start_parent(2);
    let _ = net.take(1);
    net.assoc_req(1, 1, 5);
    net.run(10_000);
    assert!(net
        .r_records(1)
        .iter()
        .any(|r| matches!(r, Record::AssocResp(a) if a.result == assoc_result::STALE)));
    let mut used = vec![];
    let ids2 = associate(&mut net, &[1, 2], 2, &mut used);
    assert!(ids2.iter().all(|(_, ae)| *ae > ids[1].1), "assoc_epoch grows across epochs");
}

#[test]
fn silent_child_is_dropped_and_parent_told() {
    let mut cfg = Net::cfg();
    cfg.t_drop_us = 300_000;
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    net.blocked[2] = true;
    for _ in 0..25 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let r = net.r_records(0);
    let d = r
        .iter()
        .find_map(|x| if let Record::Disassoc(d) = x { Some(d.clone()) } else { None })
        .expect("disassoc to parent");
    assert_eq!(d.aid, ids[1].0);
    assert_eq!(d.origin, disassoc_origin::RELAY_TIMEOUT);
    assert!(r.iter().any(|x| matches!(x, Record::MemberEvent(m) if m.slot == 2 && m.event == member_event::GONE)));
    assert_eq!(net.relay.counters.sessions_timeout, 1);
}

#[test]
fn silent_parent_makes_children_lose_it() {
    let mut cfg = Net::cfg();
    cfg.t_drop_us = 300_000;
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    net.blocked[0] = true;
    for _ in 0..25 {
        net.c(1).frame();
        net.run(17_000);
    }
    assert!(net
        .r_records(1)
        .iter()
        .any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::LOST)));
}

fn ds_open(net: &mut Net, epoch: u32, bss: u32, bitmap: u16) {
    ds_open_with_flags(net, epoch, bss, bitmap, 0);
}

fn ds_open_with_flags(net: &mut Net, epoch: u32, bss: u32, bitmap: u16, flags: u8) {
    let d = DsOpen { ds_epoch: epoch, bss_epoch: bss, port: 15, aid: 0, aid_bitmap: bitmap, data_len: 32, l: 0, flags, k: 0, j: 0 };
    net.c(0).send_r(&Record::DsOpen(d), true);
    net.run(10_000);
}

/// M5 close: the parent's kids_at_open (DS_OPEN flag KIDS_AT_OPEN) reaches
/// every member's DS_OPEN -- members at open and a late joiner -- so a child
/// numbers seqNum[] as the host; without the flag every member gets 0.
#[test]
fn ds_open_flags_reach_every_member() {
    for flags in [ds_open_flags::KIDS_AT_OPEN, 0] {
        let mut net = Net::new(3, Net::cfg());
        net.start_parent(1);
        let mut used = vec![];
        associate(&mut net, &[1], 1, &mut used);
        ds_open_with_flags(&mut net, 1, 1, 0x00FF, flags);
        assert_eq!(net.c(0).ds.clone().expect("parent ds").flags, flags);
        assert_eq!(net.c(1).ds.clone().expect("child ds").flags, flags);
        associate(&mut net, &[2], 1, &mut used);
        assert_eq!(net.c(2).ds.clone().expect("late joiner ds").flags, flags, "late joiner");
    }
}

#[test]
fn ds_membership_from_association_and_late_join() {
    let mut net = Net::new(3, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    let o0 = net.c(0).ds.clone().expect("parent ds");
    let o1 = net.c(1).ds.clone().expect("child ds");
    assert_eq!((o0.k, o0.j, o0.l), (0, 3, 3));
    assert_eq!((o1.k, o1.j), (0, 3));
    for _ in 0..10 {
        for i in [0usize, 1] {
            if let Some(set) = net.c(i).ds_take_set() {
                let aid = if i == 0 { 0u8 } else { 1 };
                let mut v = vec![aid; 32];
                v[1..9].copy_from_slice(&(set.n as u64).to_le_bytes());
                net.c(i).ds_push_input(v);
            }
            net.c(i).frame();
        }
        net.run(17_000);
    }
    let newest = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(newest >= 8, "sets flowed: {}", newest);
    associate(&mut net, &[2], 1, &mut used);
    let o2 = net.c(2).ds.clone().expect("late joiner ds");
    assert!(o2.k > newest, "K {} newest {}", o2.k, newest);
    assert_eq!(o2.j - o2.k, 3);
    assert_eq!(net.relay.counters.ds_late_joins, 1);
}

/// The native path (K1 off): losing a member halts the sequencer and
/// closes DataSharing for everyone (the host's game takes its error path).
#[test]
fn losing_a_ds_member_halts_and_closes() {
    let mut cfg = Net::cfg();
    cfg.k1_statue = false;
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    let _ = net.take(0);
    let _ = net.take(1);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[1].1, aid: ids[1].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    net.run(10_000);
    for i in [0usize, 1] {
        assert!(
            net.r_records(i).iter().any(|r| matches!(r, Record::DsClose(c) if c.reason == ds_close_reason::HALTED)),
            "station {}",
            i
        );
    }
    assert_eq!(net.relay.counters.ds_halted, 1);
    assert!(net.relay.ds_state(1).is_none());
}

/// The relay-side backlog is a memory safety valve: with a tiny window and
/// backlog the member whose queue overflows is disconnected (QUEUE_CAP).
#[test]
fn backlog_cap_disconnects_the_overflowing_member() {
    let mut cfg = Net::cfg();
    cfg.link.r_window = 8;
    cfg.r_backlog_max = 16;
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    net.blocked[1] = true;
    for r in 0..100u32 {
        net.c(0).send_r(&Record::WmRound(WmRound { bss_epoch: 1, assoc_epoch: 0, round: r, flags: 0, pkts: vec![] }), false);
        net.run(1_000);
    }
    assert!(net.relay.counters.r_cap_violations >= 1);
    assert_eq!(net.relay.counters.sessions_violation, 1);
    let snap = net.relay.snapshot();
    assert!(snap.per_session.iter().any(|s| s.slot == 0), "the parent stays");
    assert!(snap.per_session.iter().all(|s| s.slot != 1), "the child whose queue overflowed is gone");
}

/// PLAN §3.4 T_gate path: the parent keeps polling at the lobby cadence
/// (4 rounds per frame) while one child is unreachable for 3 s (< T_drop).
/// 720 rounds wait for that child (512 in its R window, the rest in the
/// relay backlog); when it comes back it gets every round in order, and
/// its 720 replies reach the parent. Nobody is disconnected.
#[test]
fn stalled_child_keeps_every_round_until_t_drop() {
    let mut net = Net::new(3, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    let _ = net.take(1);
    let _ = net.take(2);
    net.blocked[1] = true;
    let mut next_round = 1u32;
    let mut pending_rounds: Vec<u32> = Vec::new();
    let mut reply_queue: Vec<WmReply> = Vec::new();
    // child 2 answers at once; child 1 is cut off for 3 s
    let mut child2_replies = 0;
    for frame in 0..(3 * 60 + 120) {
        if frame == 3 * 60 {
            net.blocked[1] = false;
        }
        if frame < 3 * 60 {
            for _ in 0..4 {
                let rd = WmRound { bss_epoch: 1, assoc_epoch: 0, round: next_round, flags: 0, pkts: vec![] };
                assert!(net.c(0).send_r(&Record::WmRound(rd), false), "parent R queue");
                next_round += 1;
            }
        }
        for k in [1usize, 2] {
            net.c(k).frame();
        }
        net.c(0).frame();
        net.run(16_715);
        for (k, (aid, ae)) in [(1usize, ids[0]), (2, ids[1])] {
            for rd in rounds_of(net.r_records(k)) {
                let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: rd.round, aid, pkts: vec![] };
                if k == 1 {
                    pending_rounds.push(rd.round);
                    reply_queue.push(rep);
                } else {
                    child2_replies += 1;
                    net.c(2).send_r(&Record::WmReply(rep), false);
                }
            }
        }
        // child 1's runner queues its replies locally when its own R
        // window is full (never more than 512 unacked)
        while let Some(rep) = reply_queue.first().cloned() {
            if !net.c(1).send_r(&Record::WmReply(rep), false) {
                break;
            }
            reply_queue.remove(0);
        }
    }
    let total = next_round - 1;
    assert_eq!(total, 720);
    assert_eq!(pending_rounds.len() as u32, total, "child 1 got every round");
    assert!(pending_rounds.windows(2).all(|w| w[1] == w[0] + 1), "in order, no duplicate");
    assert_eq!(child2_replies, total);
    let c = &net.relay.counters;
    assert!(c.r_backlogged > 0, "the window overflowed into the backlog");
    assert_eq!(c.r_cap_violations + c.sessions_violation + c.violations + c.sessions_timeout, 0, "{:?}", c);
    assert_eq!(c.replies_fwd, 2 * total as u64, "every reply forwarded");
}

/// A child cannot make the relay disconnect the parent by flooding replies:
/// a reply with no round outstanding is the child's violation and is
/// dropped, so the parent's queue never grows.
#[test]
fn reply_flood_is_charged_to_the_child() {
    let mut net = Net::new(3, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    net.c(0).send_r(&Record::WmRound(WmRound { bss_epoch: 1, assoc_epoch: 0, round: 1, flags: 0, pkts: vec![] }), false);
    net.run(10_000);
    let (aid, ae) = ids[0];
    for i in 0..400u32 {
        let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: 1 + i, aid, pkts: vec![] };
        net.c(1).send_r(&Record::WmReply(rep), false);
        if i % 50 == 49 {
            net.run(5_000);
        }
    }
    net.run(50_000);
    let c = net.relay.counters.clone();
    assert_eq!(c.replies_fwd, 1, "only the reply to the one round");
    assert!(c.replies_without_round > 32, "{:?}", c);
    assert_eq!(c.r_cap_violations, 0);
    assert_eq!(c.sessions_violation, 1, "the flooding child is dropped");
    let snap = net.relay.snapshot();
    assert!(snap.per_session.iter().any(|s| s.slot == 0), "the parent stays");
    assert!(snap.per_session.iter().any(|s| s.slot == 2), "the other child stays");
    assert!(snap.per_session.iter().all(|s| s.slot != 1));
}

/// W = 25 lobby rounds with 7 children: up to 175 replies in flight on
/// the parent's downlink, well beyond the old 64-record cap.
#[test]
fn w25_reply_burst_fits_the_window() {
    let mut net = Net::new(8, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2, 3, 4, 5, 6, 7], 1, &mut used);
    for _ in 0..7 {
        let _ = net.take(0);
    }
    for r in 1..=25u32 {
        net.c(0).send_r(&Record::WmRound(WmRound { bss_epoch: 1, assoc_epoch: 0, round: r, flags: 0, pkts: vec![] }), false);
    }
    net.run(5_000);
    for (k, (aid, ae)) in ids.iter().enumerate() {
        let n = rounds_of(net.r_records(k + 1)).len();
        assert_eq!(n, 25);
        for r in 1..=25u32 {
            net.c(k + 1).send_r(&Record::WmReply(WmReply { bss_epoch: 1, assoc_epoch: *ae, round: r, aid: *aid, pkts: vec![] }), false);
        }
    }
    // the parent's downlink is out while the 175 replies arrive
    net.blocked[0] = true;
    for _ in 0..10 {
        for k in 1..8 {
            net.c(k).frame();
        }
        net.run(16_715);
    }
    net.blocked[0] = false;
    for _ in 0..20 {
        net.c(0).frame();
        net.run(16_715);
    }
    let replies = net.r_records(0).into_iter().filter(|r| matches!(r, Record::WmReply(_))).count();
    assert_eq!(replies, 175);
    let c = &net.relay.counters;
    assert_eq!(c.r_cap_violations + c.sessions_violation + c.violations, 0, "{:?}", c);
}

/// The host's runner restarts (new session for the same ticket) and counts
/// its epochs from 1 again, lower than before: the room's epoch state is
/// reset with the parent session, so its BSS starts and its DS_OPEN opens.
#[test]
fn parent_restart_may_restart_epochs() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(3);
    let mut used = vec![];
    associate(&mut net, &[1], 3, &mut used);
    ds_open(&mut net, 5, 3, 0x0003);
    assert_eq!(net.relay.counters.ds_opened, 1);
    assert!(net.c(1).ds.is_some());
    // host runner restarts
    net.clients[0] = Some(client(0, 0xBEEF, 50));
    net.run(30_000);
    assert!(net.c(0).is_established());
    assert_eq!(net.relay.counters.sessions_replaced, 1);
    assert_eq!(net.relay.counters.epoch_resets, 1);
    let r = net.r_records(1);
    assert!(r.iter().any(|x| matches!(x, Record::ParentState(p) if p.state == parent_state::LOST)));
    assert!(net.c(1).ds.is_none(), "the child forgot the old DataSharing session");
    // a request still aimed at the old parent fails at once
    net.assoc_req(1, 3, 7);
    net.run(10_000);
    assert!(net
        .r_records(1)
        .iter()
        .any(|x| matches!(x, Record::AssocResp(a) if a.req_id == 7 && a.result == assoc_result::NO_PARENT)));
    // new BSS with a lower epoch, re-association, DS_OPEN with ds_epoch 1
    let _ = net.take(0);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    let drops = net.relay.counters.stale_epoch_drops;
    ds_open(&mut net, 1, 1, 0x0003);
    assert_eq!(net.relay.counters.ds_opened, 2);
    assert_eq!(net.relay.counters.stale_epoch_drops, drops);
    assert!(net.relay.ds_state(1).is_some());
    assert_eq!(net.c(1).ds.as_ref().map(|d| d.epoch), Some(1));
}

/// HELLO floods: an unknown ticket costs O(1) and keeps no state whatever
/// the number of spoofed sources; a known ticket id with a bad key from
/// many sources is held to the per-ticket rate (bounded key derivations).
#[test]
fn hello_flood_is_constant_time_and_bounded() {
    let mut net = Net::new(2, Net::cfg());
    let mk = |t: &Ticket, sid: u64| {
        let keys = t.session_keys(sid);
        let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
        let hello = Hello { proto: PROTO_VERSION, ticket_id: t.id, mac: [0; 6], build_hash: [0; 8], rom_sha1: [0; 20], client_time_ms: 99 };
        build_hello(&h, &hello, &keys.c2s)
    };
    let unknown = mk(&Ticket::random(), 0xF00D);
    let src = |k: u32| SocketAddr::new(IpAddr::V4(Ipv4Addr::from(0x0A00_0000u32.wrapping_add(k.wrapping_mul(2_654_435_761)))), 4000);
    // 20k HELLO/s: 20 per 1 ms step, with the legitimate sessions running
    let t0 = std::time::Instant::now();
    for k in 0..1_000_000u32 {
        net.relay.on_datagram(net.now, src(k), &unknown);
        if k % 20 == 19 {
            net.run(1_000);
        }
    }
    let unknown_secs = t0.elapsed().as_secs_f64();
    assert_eq!(net.relay.counters.hello_unknown_ticket, 1_000_000);
    assert_eq!(net.relay.hello_limiter_slots(), blt2_net::relay::HELLO_IP_SLOTS);
    // 1M HELLOs: about 0.1 s here; the old limiter needed ~300 us each at
    // 160k sources. A generous bound for a loaded machine:
    assert!(unknown_secs < 3.0, "1M unknown-ticket HELLOs took {:.2} s", unknown_secs);
    // known ticket id (slot 1), wrong secret, 200k sources over 10 s
    let mut bad = Ticket::random();
    bad.id = Ticket::dev(SECRET, "SCN", 1).id;
    let forged = mk(&bad, 0xBAD);
    let t1 = std::time::Instant::now();
    let before = net.relay.counters.clone();
    for k in 0..200_000u32 {
        net.relay.on_datagram(net.now, src(2_000_000 + k), &forged);
        if k % 20 == 19 {
            net.run(1_000);
        }
    }
    let c = &net.relay.counters;
    let verified = c.hello_bad_tag - before.hello_bad_tag;
    // per-ticket bucket: burst 20 + 10/s over 10 s
    assert!(verified <= 20 + 10 * 10 + 1, "tag checks {}", verified);
    // SEC1-15 (3.5): the gate is the ticket's FAILED-tag budget; a source outside this dev room's
    // private ranges is refused before any tag check (hello_dev_nonprivate), at no crypto cost
    assert!(
        (c.hello_ticket_limited - before.hello_ticket_limited) + (c.hello_dev_nonprivate - before.hello_dev_nonprivate) >= 199_000
    );
    assert!(t1.elapsed().as_secs_f64() < 3.0);
    // the legitimate sessions are untouched
    net.run(20_000);
    assert_eq!(net.relay.session_count(), 2);
    assert_eq!(net.relay.counters.sessions_timeout, 0);
}

/// SEC1-15 (3.5): forged HELLOs naming a known ticket id are charged to the
/// ticket's failed-tag budget, not to the bucket of the real holder: while the
/// budget is empty the holder, reconnecting after the budget refilled a
/// little, still gets in (before, the per-ticket bucket was charged before
/// the tag check and the flood locked the real player out).
#[test]
fn forged_hellos_do_not_lock_the_ticket_holder_out() {
    let mut net = Net::new(2, Net::cfg());
    let real = Ticket::dev(SECRET, "SCN", 1);
    let forged_t = Ticket { id: real.id, secret: [0x42; 32] };
    let mk = |sid: u64| {
        let keys = forged_t.session_keys(sid);
        let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
        let hello = Hello { proto: PROTO_VERSION, ticket_id: real.id, mac: [0; 6], build_hash: [0; 8], rom_sha1: [0; 20], client_time_ms: 99 };
        build_hello(&h, &hello, &keys.c2s)
    };
    let before = net.relay.counters.clone();
    for k in 0..200u32 {
        let src = SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 8, (k / 200) as u8, (k % 200) as u8 + 1)), 5000);
        net.relay.on_datagram(net.now, src, &mk(0xF000 + k as u64));
    }
    let c = &net.relay.counters;
    assert_eq!(c.hello_bad_tag - before.hello_bad_tag, 20, "the failed-tag budget (burst 20) bounds the tag checks");
    assert_eq!(c.hello_ticket_limited - before.hello_ticket_limited, 180);
    // the real client reconnects (new session id, newer time) from its own address: its first HELLO meets the empty
    // budget (SEC5-REV-3: the holder's address is not exempt), a retransmission after the refill (10/s) gets in
    net.clients[1] = Some(client(1, 0x9001, 500));
    net.run(1_000_000);
    assert!(net.c(1).is_established(), "the holder is not locked out by the flood");
    assert_eq!(net.relay.counters.hello_ok, 3);
}

/// SEC5-REV-3: forged HELLOs whose source is the holder's own last verified
/// address (a spoofer) are not exempt from the failed-tag budget: the tag
/// checks stay bounded (burst 20) and the rest is refused before the check.
/// The holder itself gets in once the budget has refilled.
#[test]
fn forged_hellos_from_the_holders_address_are_bounded_too() {
    let mut cfg = Net::cfg();
    cfg.hello_per_ip = false; // isolate the per-ticket failed-tag budget
    let mut net = Net::new(2, cfg);
    let real = Ticket::dev(SECRET, "SCN", 1);
    let forged_t = Ticket { id: real.id, secret: [0x42; 32] };
    let holder = addr(1, 0); // slot 1's address (its HELLO verified from here)
    let mk = |sid: u64| {
        let keys = forged_t.session_keys(sid);
        let h = Header { kind: KIND_HELLO, echo: false, session_id: sid, seq: 1, r_ack: 0, r_sack: 0, t_tx: 1, t_echo: 0, t_held: 0 };
        let hello = Hello { proto: PROTO_VERSION, ticket_id: real.id, mac: [0; 6], build_hash: [0; 8], rom_sha1: [0; 20], client_time_ms: 99 };
        build_hello(&h, &hello, &keys.c2s)
    };
    let before = net.relay.counters.clone();
    for k in 0..200u32 {
        net.relay.on_datagram(net.now, holder, &mk(0xF000 + k as u64));
    }
    let c = &net.relay.counters;
    assert_eq!(c.hello_bad_tag - before.hello_bad_tag, 20, "tag checks from the holder's own address are bounded too");
    assert_eq!(c.hello_ticket_limited - before.hello_ticket_limited, 180);
    net.clients[1] = Some(client(1, 0x9001, 500));
    net.run(1_000_000);
    assert!(net.c(1).is_established(), "the holder gets in after the budget refilled");
}

/// SEC1-12 (3.5): on the DEDICATED relay a HELLO whose client time is more than
/// 15 minutes ahead of the relay's clock gets REJECT STALE_HELLO and is never
/// stored, so a ticket holder cannot park a far-future time to lock the real
/// player out; 14 minutes ahead is accepted (clients' clocks are often off).
#[test]
fn far_future_hello_time_is_refused() {
    let mut net = Net::new(2, RelayConfig { strict: true, l_policy: LPolicy::Fixed(3), ..RelayConfig::dedicated() });
    let now_ms = blt2_net::util::unix_ms();
    // slot 1 reconnects with a time 14 minutes ahead: fine (clocks differ)
    net.clients[1] = Some(client(1, 0x9001, now_ms + 14 * 60_000));
    net.run(100_000);
    assert!(net.c(1).is_established());
    // another new session of the same ticket with a time 16 minutes ahead: refused, the old session stays
    net.clients[1] = Some(client(1, 0x9002, now_ms + 16 * 60_000));
    net.run(100_000);
    assert!(!net.c(1).is_established());
    assert!(net.events[1].iter().any(|e| matches!(e, ClientEvent::Rejected(r) if *r == reject_reason::STALE_HELLO)), "{:?}", net.events[1]);
    assert_eq!(net.relay.counters.hello_ok, 3);
    // the stored time is the accepted one: the real holder's next HELLO still passes
    net.clients[1] = Some(client(1, 0x9003, now_ms + 14 * 60_000 + 1000));
    net.run(100_000);
    assert!(net.c(1).is_established());
    assert_eq!(net.relay.counters.hello_ok, 4);
}

/// SEC5-REV-1: in LAN mode the server is a player's own device, its clock is
/// often wrong (offline console, manual time): a host whose clock is an hour
/// behind or an hour ahead of the clients must not refuse correctly timed
/// clients (3.1 behaviour: no future bound).
#[test]
fn lan_relay_accepts_clients_whatever_the_host_clock() {
    let now_ms = blt2_net::util::unix_ms();
    assert_eq!(Net::cfg().hello_future_ms, 0, "LAN default: no bound");
    // host clock an hour behind = client times an hour ahead of it; host clock an hour ahead = client times behind
    for (k, t) in [now_ms + 3_600_000, now_ms.saturating_sub(3_600_000), now_ms + 86_400_000].into_iter().enumerate() {
        let mut net = Net::new(2, Net::cfg());
        net.clients[1] = Some(client(1, 0x9100 + k as u64, t));
        net.run(100_000);
        assert!(net.c(1).is_established(), "client time {}", t);
        assert!(!net.events[1].iter().any(|e| matches!(e, ClientEvent::Rejected(_))), "{:?}", net.events[1]);
        assert_eq!(net.relay.counters.hello_ok, 3);
    }
}

/// The client's address changes after its first HELLO but before WELCOME
/// arrives: its next HELLO (fresh seq) from the new address migrates the
/// session instead of being ignored as a replay.
#[test]
fn hello_from_new_address_before_welcome_migrates() {
    let mut net = Net::new(2, Net::cfg());
    let mut c = client(1, 0x7171, 77);
    let old = net.addrs[1];
    for d in c.poll(net.now) {
        net.relay.on_datagram(net.now, old, &d);
    }
    net.relay.flush(net.now);
    let _ = net.relay.take_out(); // WELCOME lost
    assert_eq!(net.relay.counters.sessions_replaced, 1);
    net.clients[1] = Some(c);
    net.addrs[1] = addr(1, 5);
    for _ in 0..30 {
        net.c(1).frame();
        net.run(17_000);
    }
    assert!(net.c(1).is_established());
    let c = &net.relay.counters;
    assert!(c.hello_retransmit >= 1);
    assert!(c.path_migrations >= 1);
    let snap = net.relay.snapshot();
    let s = snap.per_session.iter().find(|s| s.slot == 1).unwrap();
    assert!(s.validated, "new path validated");
    assert_eq!(s.addr, addr(1, 5).to_string());
}

#[test]
fn runner_restart_replaces_session_and_cleans_association() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    net.clients[1] = Some(client(1, 0x9999, 5));
    net.run(20_000);
    assert!(!net.c(1).is_established(), "older client time: HELLO ignored");
    assert!(net.relay.counters.hello_stale >= 1);
    net.clients[1] = Some(client(1, 0xAAAA, 50));
    net.run(20_000);
    assert!(net.c(1).is_established());
    assert_eq!(net.relay.counters.sessions_replaced, 1);
    assert!(net.r_records(0).iter().any(|r| matches!(r, Record::Disassoc(d) if d.aid == ids[0].0)));
}

#[test]
fn build_mismatch_is_rejected() {
    let mut net = Net::new(2, Net::cfg());
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", 1), 0x7777, 99);
    c.build_hash = *b"OTHERBLD";
    net.clients[1] = Some(Client::new(c));
    net.run(20_000);
    assert!(net
        .take(1)
        .iter()
        .any(|e| matches!(e, ClientEvent::Rejected(r) if *r == reject_reason::BUILD_MISMATCH)));
}

/// E12-2 helper: a room of `builds.len()` slots whose stations present the given build hashes; only the slots in
/// `first` connect at the start (the others are added by the test).
fn e12_net(builds: &[[u8; 8]], first: &[usize]) -> Net {
    let mut relay = Relay::new_seeded(Net::cfg(), 9);
    let n = builds.len();
    let members: Vec<(Ticket, u8, u8)> =
        (0..n as u8).map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 })).collect();
    relay.open_room(1, "SCN", &members, 600_000_000, true);
    let clients = (0..n as u8)
        .map(|s| {
            if first.contains(&(s as usize)) {
                Some(e12_client(s, builds[s as usize]))
            } else {
                None
            }
        })
        .collect();
    Net {
        relay,
        clients,
        addrs: (0..n).map(|i| addr(i, 0)).collect(),
        now: 1_000,
        events: vec![Vec::new(); n],
        blocked: vec![false; n],
        down_blocked: vec![false; n],
        up_delay_us: 0,
        uplink: std::collections::VecDeque::new(),
    }
}

fn e12_client(slot: u8, build: [u8; 8]) -> Client {
    let mut c = ClientConfig::new(Ticket::dev(SECRET, "SCN", slot), 0x100 + slot as u64, 10);
    c.mac = [0, 9, 0xBF, 0, 0, slot];
    c.build_hash = build;
    Client::new(c)
}

fn rejected_4(evs: &[ClientEvent]) -> bool {
    evs.iter().any(|e| matches!(e, ClientEvent::Rejected(r) if *r == reject_reason::BUILD_MISMATCH))
}

/// E12-2: a child of another build connects BEFORE the host. The host's HELLO decides the room's build: the host is
/// admitted and the odd child (not the host) gets REJECT BUILD_MISMATCH, on its own established link.
#[test]
fn e12_2_child_first_the_odd_child_is_refused_not_the_host() {
    let mut net = e12_net(&[*b"HOSTBLD0", *b"ODDBLD00"], &[1]);
    net.run(30_000);
    assert!(net.c(1).is_established(), "a child before the host is admitted (the room is not pinned yet)");
    net.clients[0] = Some(e12_client(0, *b"HOSTBLD0"));
    net.run(60_000);
    assert!(net.c(0).is_established(), "the host is never refused for a child's build");
    let host_ev = net.take(0);
    assert!(!rejected_4(&host_ev), "no REJECT for the host: {:?}", host_ev);
    let child_ev = net.take(1);
    assert!(rejected_4(&child_ev), "the odd child gets REJECT 4");
    assert!(!net.c(1).is_established());
    // the odd child cannot come back into the host's room with its build
    let mut again = ClientConfig::new(Ticket::dev(SECRET, "SCN", 1), 0x777, 20);
    again.mac = [0, 9, 0xBF, 0, 0, 1];
    again.build_hash = *b"ODDBLD00";
    net.clients[1] = Some(Client::new(again));
    net.run(60_000);
    assert!(rejected_4(&net.take(1)));
}

/// E12-2: two children before the host, one with the host's build and one odd: both are admitted (nothing is pinned by a
/// child), then only the odd one is refused when the host arrives. The good child is never refused for the odd one's build.
#[test]
fn e12_2_only_the_children_of_another_build_are_refused() {
    let mut net = e12_net(&[*b"HOSTBLD0", *b"ODDBLD00", *b"HOSTBLD0"], &[1, 2]);
    net.run(30_000);
    assert!(net.c(1).is_established());
    assert!(net.c(2).is_established(), "the good child is admitted although the odd one came first");
    assert!(!rejected_4(&net.take(2)));
    net.clients[0] = Some(e12_client(0, *b"HOSTBLD0"));
    net.run(60_000);
    assert!(net.c(0).is_established());
    assert!(net.c(2).is_established(), "the child of the host's build stays");
    assert!(!rejected_4(&net.take(2)));
    assert!(!rejected_4(&net.take(0)));
    assert!(rejected_4(&net.take(1)), "the odd child is refused when the host arrives");
}

/// E12-2: the odd child pinned the room first; the host's build replaces the pin, and a later child of the host's build
/// is admitted (before the fix the host was refused and the room stayed bound to the odd build).
#[test]
fn e12_2_host_pin_replaces_a_childs_pin() {
    let mut net = e12_net(&[*b"HOSTBLD0", *b"ODDBLD00", *b"HOSTBLD0"], &[1]);
    net.run(30_000);
    assert!(net.c(1).is_established());
    net.clients[0] = Some(e12_client(0, *b"HOSTBLD0"));
    net.run(60_000);
    assert!(net.c(0).is_established());
    assert!(rejected_4(&net.take(1)));
    net.clients[2] = Some(e12_client(2, *b"HOSTBLD0"));
    net.run(60_000);
    assert!(net.c(2).is_established(), "a child of the host's build is admitted");
    assert!(!rejected_4(&net.take(2)));
    assert!(net.c(0).is_established());
}

/// E12-2: good child, then odd child, then the host (the provisional pin already equals the host's build): the odd child
/// is still evicted when the host arrives (review round 1).
#[test]
fn e12_2_good_child_then_odd_child_then_host_evicts_the_odd_child() {
    let mut net = e12_net(&[*b"HOSTBLD0", *b"HOSTBLD0", *b"ODDBLD00"], &[1]);
    net.run(30_000);
    assert!(net.c(1).is_established());
    net.clients[2] = Some(e12_client(2, *b"ODDBLD00"));
    net.run(30_000);
    assert!(net.c(2).is_established(), "the odd child is admitted while the pin is only provisional");
    net.clients[0] = Some(e12_client(0, *b"HOSTBLD0"));
    net.run(60_000);
    assert!(net.c(0).is_established());
    assert!(net.c(1).is_established(), "the good child stays");
    assert!(!rejected_4(&net.take(0)));
    assert!(!rejected_4(&net.take(1)));
    assert!(rejected_4(&net.take(2)), "the odd child gets REJECT 4 although the pin already equalled the host build");
    assert!(!net.c(2).is_established());
}

/// E12-2: once the host has pinned the room, a child of another build is refused at its HELLO as before (host first).
#[test]
fn e12_2_host_first_still_refuses_the_odd_child() {
    let mut net = e12_net(&[*b"HOSTBLD0", *b"ODDBLD00"], &[0]);
    net.run(30_000);
    assert!(net.c(0).is_established());
    net.clients[1] = Some(e12_client(1, *b"ODDBLD00"));
    net.run(60_000);
    assert!(rejected_4(&net.take(1)));
    assert!(net.c(0).is_established());
    assert!(!rejected_4(&net.take(0)));
}

#[test]
fn rebinding_is_validated() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let new_addr = addr(1, 7);
    net.addrs[1] = new_addr;
    for _ in 0..20 {
        net.c(1).frame();
        net.run(17_000);
    }
    let c = &net.relay.counters;
    assert_eq!(c.path_migrations, 1);
    assert!(c.path_validated >= 3, "{}", c.path_validated);
    let snap = net.relay.snapshot();
    let s = snap.per_session.iter().find(|s| s.slot == 1).unwrap();
    assert!(s.validated);
    assert_eq!(s.addr, new_addr.to_string());
}

#[test]
fn unvalidated_path_never_exceeds_3x() {
    let mut net = Net::new(1, Net::cfg());
    let mut c = client(0, 0x4242, 100);
    let a = addr(5, 9);
    let mut recv = 0u64;
    for d in c.poll(net.now) {
        recv += d.len() as u64;
        net.relay.on_datagram(net.now, a, &d);
    }
    let mut sent = 0u64;
    for _ in 0..3000 {
        net.relay.poll(net.now);
        net.relay.flush(net.now);
        for o in net.relay.take_out() {
            if o.dst == a {
                sent += o.bytes.len() as u64;
            }
        }
        net.now += 1_000;
    }
    assert!(sent > 0 && sent <= 3 * recv, "sent {} recv {}", sent, recv);
}

/// M3a fix round 1: a child's downlink saturated by rounds (more than the
/// 4-per-frame budget, as in the lobby at R_cont = 4 plus acks) must still
/// carry the parent's beacons. A beacon the budget defers is kept and rides
/// in a later datagram (latest wins) instead of being dropped.
#[test]
fn beacons_survive_a_round_saturated_child_downlink() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let _ids = associate(&mut net, &[1], 1, &mut used);
    let _ = net.take(1);
    // the parent's own uplink must not be the bottleneck (the Rust reference
    // client drops a deferred U item): only the relay's child downlink is
    net.c(0).link_mut().cfg.budget_per_frame = 64;
    let mut published = 0u32;
    let mut round = 1u32;
    // 600 ms: a round every 2 ms (2x the budget), a new beacon version
    // every 12 ms (one beacon period of the MB lobby)
    for ms in 0..600u32 {
        if ms % 2 == 0 {
            let r = WmRound {
                bss_epoch: 1,
                assoc_epoch: 0,
                round,
                flags: 0,
                pkts: vec![WmPacket { dest: 0xFFFF, port: 1, prio: 1, data: vec![round as u8; 120] }],
            };
            round += 1;
            net.c(0).send_r(&Record::WmRound(r), false);
        }
        if ms % 12 == 0 {
            published += 1;
            let b = Beacon { bss_epoch: 1, version: published, flags: 3, pparam: vec![0; 64], ginfo: vec![7; 112] };
            net.c(0).send_u(&Record::Beacon(b));
        }
        net.run(1_000);
    }
    net.run(50_000);
    let evs = net.take(1);
    let versions: Vec<u32> = evs
        .iter()
        .filter_map(|e| if let ClientEvent::Beacon(b) = e { Some(b.version) } else { None })
        .collect();
    let mut distinct = versions.clone();
    distinct.sort();
    distinct.dedup();
    assert!(
        distinct.len() as u32 * 10 >= published * 8,
        "child saw {} of {} beacon versions ({:?})",
        distinct.len(),
        published,
        versions
    );
    assert!(versions.windows(2).all(|w| w[0] <= w[1]), "latest wins: never an older version after a newer one");
    assert!(net.relay.counters.items_kept > 0, "the budget deferred some beacon (test premise)");
    assert_eq!(net.relay.counters.items_dropped, 0);
}

/// M3a fix round 2 (verifier): an OK ASSOC_RESP that reaches the relay after
/// the request expired (T_connect) is not applied; the parent, which applied
/// it before sending, is told with a DISASSOC for that aid and epoch, and the
/// child never sees an OK.
#[test]
fn late_ok_assoc_resp_after_t_connect_disassociates_the_parent() {
    let mut cfg = Net::cfg();
    cfg.t_connect_us = 200_000;
    let mut net = Net::new(2, cfg);
    net.start_parent(4);
    net.assoc_req(1, 4, 11);
    net.run(5_000);
    let reqs: Vec<AssocReq> = net
        .r_records(0)
        .into_iter()
        .filter_map(|r| match r {
            Record::AssocReq(a) => Some(a),
            _ => None,
        })
        .collect();
    assert_eq!(reqs.len(), 1, "forwarded to the parent");
    let req = reqs[0].clone();
    // the parent sits on it past T_connect: the child is told TIMEOUT
    for _ in 0..16 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let r1 = net.r_records(1);
    assert!(
        r1.iter().any(|x| matches!(x, Record::AssocResp(a) if a.result == assoc_result::TIMEOUT && a.req_id == 11)),
        "{:?}",
        r1
    );
    // ... then answers OK (it applied it already: CONNECTED, child_bitmap)
    let resp = AssocResp {
        bss_epoch: req.bss_epoch,
        assoc_epoch: req.assoc_epoch,
        req_id: req.req_id,
        child_slot: req.child_slot,
        result: assoc_result::OK,
        aid: 1,
        parent_max: 512,
        child_max: 48,
    };
    net.c(0).send_r(&Record::AssocResp(resp), true);
    for _ in 0..4 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let r0 = net.r_records(0);
    assert!(
        r0.iter().any(|x| matches!(x, Record::Disassoc(d) if d.aid == 1
            && d.assoc_epoch == req.assoc_epoch && d.bss_epoch == 4
            && d.origin == disassoc_origin::RELAY_TIMEOUT)),
        "parent told: {:?}",
        r0
    );
    assert!(
        net.r_records(1).iter().all(|x| !matches!(x, Record::AssocResp(a) if a.result == assoc_result::OK)),
        "child never sees an OK"
    );
    assert_eq!(net.relay.counters.assoc_resp_unclaimed, 1);
    // a normal association afterwards is unaffected
    net.assoc_req(1, 4, 12);
    net.run(5_000);
    let mut used = vec![];
    net.parent_accept_all(&mut used);
    let ok = net.assoc_ok(1).expect("re-association OK");
    assert_eq!(ok.aid, 1);
    assert_eq!(net.relay.counters.assoc_resp_unclaimed, 1);
}

/// M3a fix round 2: a child's DISASSOC naming an older association (layer A
/// leaving a stale OK ASSOC_RESP) is dropped as stale and does not cancel the
/// request the child has pending; a DISASSOC with assoc_epoch 0 still does.
#[test]
fn stale_child_disassoc_keeps_the_pending_request() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(6);
    let mut used = vec![];
    let ae = associate(&mut net, &[1], 6, &mut used)[0];
    // the child asks again (the relay replaces the association) ...
    net.assoc_req(1, 6, 2);
    net.run(5_000);
    // ... and then leaves the old association by its epoch
    let d = Disassoc {
        bss_epoch: 6,
        assoc_epoch: ae.1,
        aid: ae.0,
        origin: disassoc_origin::CHILD,
        reason: 3,
        child_slot: NO_SLOT,
    };
    net.c(1).send_r(&Record::Disassoc(d.clone()), true);
    net.run(5_000);
    used.clear();
    let resps = net.parent_accept_all(&mut used);
    assert_eq!(resps.len(), 1, "the new request reached the parent");
    let ok = net.assoc_ok(1).expect("the pending request was answered");
    assert_eq!(ok.req_id, 2);
    assert!(ok.assoc_epoch > ae.1);
    // assoc_epoch 0 = leave whatever is in place, pending included
    net.assoc_req(1, 6, 3);
    net.run(5_000);
    let d0 = Disassoc { assoc_epoch: 0, aid: 0, ..d };
    net.c(1).send_r(&Record::Disassoc(d0), true);
    net.run(5_000);
    used.clear();
    assert!(net.parent_accept_all(&mut used).len() <= 1);
    assert!(net.assoc_ok(1).is_none(), "request 3 cancelled");
}

// ---------------------------------------------------------------- M3b

fn parent_round(net: &mut Net, bss: u32, round: u32) {
    let rd = WmRound { bss_epoch: bss, assoc_epoch: 0, round, flags: 0, pkts: vec![] };
    assert!(net.c(0).send_r(&Record::WmRound(rd), false));
}

/// Index of each record kind the parent received, in order.
fn parent_order(recs: &[Record]) -> (Vec<u32>, Option<usize>, Vec<usize>) {
    let mut rounds = Vec::new();
    let mut idx = Vec::new();
    let mut dis = None;
    for (i, r) in recs.iter().enumerate() {
        match r {
            Record::WmReply(x) => {
                rounds.push(x.round);
                idx.push(i);
            }
            Record::Disassoc(_) if dis.is_none() => dis = Some(i),
            _ => {}
        }
    }
    (rounds, dis, idx)
}

/// M3a VERIFY_FINAL review item 1: a child's reply and its DISASSOC in one
/// datagram -- the parent gets the reply first, then the DISASSOC (the
/// child's runner reported the reply's packets SUCCESS when it went out).
#[test]
fn child_leave_delivers_reply_before_disassoc_same_datagram() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let (aid, ae) = ids[0];
    let _ = net.take(0);
    parent_round(&mut net, 1, 1);
    net.run(5_000);
    assert_eq!(rounds_of(net.r_records(1)).len(), 1);
    let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: 1, aid, pkts: vec![WmPacket { dest: 1, port: 1, prio: 0, data: vec![7; 10] }] };
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ae, aid, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
    // both queued before the client's next datagram: one datagram
    net.c(1).send_r(&Record::WmReply(rep), false);
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(10_000);
    let recs = net.r_records(0);
    let (rounds, dis_at, idx) = parent_order(&recs);
    assert_eq!(rounds, vec![1], "the reply reaches the parent: {:?}", recs);
    let dis_at = dis_at.expect("DISASSOC to the parent");
    assert!(idx[0] < dis_at, "reply before the DISASSOC");
    assert_eq!(net.relay.counters.child_leave_replies_kept, 1);
}

/// The relay forwarded the reply, the parent missed that datagram, and the
/// child leaves right after: the reply is retransmitted, before the
/// DISASSOC (it used to be voided into a NOP).
#[test]
fn child_leave_keeps_a_reply_the_parent_has_not_acked() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let (aid, ae) = ids[0];
    let _ = net.take(0);
    parent_round(&mut net, 1, 1);
    net.run(5_000);
    let _ = net.take(1);
    net.blocked[0] = true;   // the parent's link drops what comes now
    let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: 1, aid, pkts: vec![WmPacket { dest: 1, port: 1, prio: 0, data: vec![9; 6] }] };
    net.c(1).send_r(&Record::WmReply(rep), false);
    net.run(2_000);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ae, aid, origin: disassoc_origin::CHILD, reason: 3, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(3_000);
    net.blocked[0] = false;
    for _ in 0..20 {
        net.c(0).frame();
        net.run(17_000);
    }
    let recs = net.r_records(0);
    let (rounds, dis_at, idx) = parent_order(&recs);
    assert_eq!(rounds, vec![1], "reply retransmitted to the parent: {:?}", recs);
    assert!(idx[0] < dis_at.expect("DISASSOC"), "reply before the DISASSOC");
}

/// Parent-initiated teardown (its RESET) still voids the replies of the
/// children it deauths: the parent has reset its tables and must not get
/// them.
#[test]
fn parent_reset_still_voids_queued_replies() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let (aid, ae) = ids[0];
    parent_round(&mut net, 1, 1);
    net.run(5_000);
    let _ = net.take(0);
    net.blocked[0] = true;
    let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round: 1, aid, pkts: vec![] };
    net.c(1).send_r(&Record::WmReply(rep), false);
    net.run(3_000);
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    // the parent's own datagrams still reach the relay while its downlink is blocked
    net.c(0).send_r(&Record::ParentState(reset), true);
    let saved = net.blocked[0];
    net.blocked[0] = false;
    net.c(0).frame();
    net.step();
    net.blocked[0] = saved;
    net.run(3_000);
    net.blocked[0] = false;
    for _ in 0..10 {
        net.c(0).frame();
        net.run(17_000);
    }
    let (rounds, _, _) = parent_order(&net.r_records(0));
    assert!(rounds.is_empty(), "voided by the parent's RESET: {:?}", rounds);
    assert_eq!(net.relay.counters.child_leave_replies_kept, 0);
}

/// M3a VERIFY_FINAL review item 2: replies must be in round order, to a
/// round sent to the child, inside the reply window.
#[test]
fn replies_are_ordered_and_windowed() {
    let mut cfg = Net::cfg();
    cfg.max_violations = 1000;
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let (aid, ae) = ids[0];
    for r in 1..=(REPLY_WINDOW + 10) {
        parent_round(&mut net, 1, r);
        if r % 100 == 0 {
            for _ in 0..3 {
                net.c(0).frame();
                net.c(1).frame();
                net.run(17_000);
            }
        }
    }
    for _ in 0..30 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let _ = net.take(1);
    let _ = net.take(0);
    let send = |net: &mut Net, round: u32| {
        let rep = WmReply { bss_epoch: 1, assoc_epoch: ae, round, aid, pkts: vec![] };
        net.c(1).send_r(&Record::WmReply(rep), false);
        net.run(3_000);
    };
    send(&mut net, 5);                       // older than the window
    send(&mut net, REPLY_WINDOW + 5);        // in the window: forwarded
    send(&mut net, REPLY_WINDOW + 5);        // the same round again
    send(&mut net, REPLY_WINDOW + 4);        // an older round
    send(&mut net, REPLY_WINDOW + 50);       // never sent
    send(&mut net, REPLY_WINDOW + 6);        // next one: forwarded
    for _ in 0..5 {
        net.c(0).frame();
        net.run(17_000);
    }
    let (rounds, _, _) = parent_order(&net.r_records(0));
    assert_eq!(rounds, vec![REPLY_WINDOW + 5, REPLY_WINDOW + 6]);
    let c = &net.relay.counters;
    assert_eq!(c.replies_out_of_window, 1, "{:?}", c);
    assert_eq!(c.replies_out_of_order, 3, "{:?}", c);
}

/// M3b beacon loss: while the parent's link is stalled the relay stops
/// pushing its cached beacon, so the children stop hearing it.
#[test]
fn no_cached_beacon_push_while_the_parent_is_stalled() {
    let mut cfg = Net::cfg();
    cfg.t_drop_us = 5_000_000;
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0; 64], ginfo: vec![1; 16] };
    net.c(0).send_u(&Record::Beacon(b));
    for _ in 0..60 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let beacons = |net: &mut Net| net.take(1).into_iter().filter(|e| matches!(e, ClientEvent::Beacon(_))).count();
    assert!(beacons(&mut net) >= 1, "beacon pushed while the parent is live");
    net.blocked[0] = true;
    for _ in 0..40 {
        net.c(1).frame();
        net.run(17_000);
    }
    let _ = beacons(&mut net);   // up to the stall (500 ms)
    for _ in 0..150 {
        net.c(1).frame();
        net.run(17_000);
    }
    assert_eq!(beacons(&mut net), 0, "no push after the parent stalled");
    assert!(net.relay.counters.beacon_push_skipped_stalled >= 2);
}

/// M5 fix round: the automatic L of a DataSharing open covers every room
/// member. A background result is reused only for the member list its job
/// ran on, and a slot between relay sessions (its runner re-INITs WM) counts
/// with its parked history.
fn auto_l_net() -> Net {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(9);
    cfg.async_l = true;
    // the M5 background-result path alone (no U3I-7 first-game step)
    cfg.l_first_step = 0;
    let mut net = Net::new(3, cfg);
    net.up_delay_us = 3_000;
    net.start_parent(1);
    // 61 s of lobby traffic from every station
    for _ in 0..(61_000 / 17) {
        for i in 0..3 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net
}

#[test]
fn auto_l_background_result_reused_for_the_same_members() {
    let mut net = auto_l_net();
    let jobs = net.relay.take_l_jobs(net.now);
    assert_eq!(jobs.len(), 1);
    net.relay.set_l_result_why(jobs[0].room, 6, jobs[0].at_us, 0.1, "test result".into());
    net.run(1_000);
    ds_open(&mut net, 1, 1, 0x00FF);
    assert_eq!(net.relay.counters.auto_l_cached, 1, "{}", net.relay.counters.auto_l_why);
    assert_eq!(net.relay.counters.auto_l_cache_member_miss, 0);
    assert_eq!(net.c(0).ds.clone().expect("parent ds").l, 6);
}

/// R-1b: DS_OPEN is not rate limited and each automatic choice replays the
/// room's history on the relay thread, so a parent opening DataSharing
/// again and again gets the room's previous choice for 10 s
/// (`L_OPEN_MIN_US`), then a new one. A real room opens it once per match.
#[test]
fn auto_l_ds_open_storm_replays_once_per_10_s() {
    let mut net = auto_l_net();
    ds_open(&mut net, 1, 1, 0x00FF);
    let l1 = net.c(0).ds.clone().expect("parent ds").l;
    assert_eq!(net.relay.counters.auto_l_runs, 1);
    assert!(net.relay.counters.auto_l_why.contains("computed now"), "{}", net.relay.counters.auto_l_why);
    for epoch in 2..=40u32 {
        ds_open(&mut net, epoch, 1, 0x00FF);
        let ds = net.c(0).ds.clone().expect("parent ds");
        assert_eq!((ds.epoch, ds.l), (epoch, l1));
    }
    assert_eq!(net.relay.counters.auto_l_runs, 1, "{}", net.relay.counters.auto_l_why);
    assert!(net.relay.counters.auto_l_why.contains("reused"), "{}", net.relay.counters.auto_l_why);
    for _ in 0..(10_000 / 17) {
        for i in 0..3 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 41, 1, 0x00FF);
    assert_eq!(net.c(0).ds.clone().unwrap().epoch, 41);
    assert_eq!(net.relay.counters.auto_l_runs, 2);
    assert!(!net.relay.counters.auto_l_why.contains("reused"), "{}", net.relay.counters.auto_l_why);
}

#[test]
fn auto_l_member_change_recomputes_and_parked_slot_counts() {
    let mut net = auto_l_net();
    let jobs = net.relay.take_l_jobs(net.now);
    assert_eq!(jobs.len(), 1);
    net.relay.set_l_result_why(jobs[0].room, 6, jobs[0].at_us, 0.1, "test result".into());
    // slot 2's relay session ends (silent past T_drop): its history is parked
    net.blocked[2] = true;
    for _ in 0..(6_000 / 17) {
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    assert!(net.relay.snapshot().per_session.iter().all(|s| s.slot != 2), "slot 2 between sessions");
    ds_open(&mut net, 1, 1, 0x00FF);
    let c = &net.relay.counters;
    assert_eq!(c.auto_l_cached, 0, "{}", c.auto_l_why);
    assert_eq!(c.auto_l_cache_member_miss, 1);
    assert!(c.auto_l_why.contains("computed now"), "{}", c.auto_l_why);
    assert!(c.auto_l_why.contains("slot2:"), "parked slot 2 is a member: {}", c.auto_l_why);
    let l = net.c(0).ds.clone().expect("parent ds").l;
    assert!(l >= 2 && l <= 9 && l != 6, "computed L {}", l);
}

// ------------------------------------------------------------ M6 quit fix

/// One DataSharing frame of a 2-station room: each station takes the next
/// set it has (if `take[i]`) and pushes one input per frame (`push[i]`,
/// whether or not it took a set), then 17 ms pass.
fn ds_frame(net: &mut Net, take: [bool; 2], push: [bool; 2]) -> [Option<u64>; 2] {
    let mut got = [None, None];
    for i in [0usize, 1] {
        if take[i] {
            got[i] = net.c(i).ds_take_set().map(|s| s.n as u64);
        }
        if push[i] && net.c(i).ds.is_some() {
            let mut v = vec![i as u8; 32];
            v[1..9].copy_from_slice(&(net.c(i).ds.as_ref().unwrap().next_input()).to_le_bytes());
            net.c(i).ds_push_input(v);
        }
        net.c(i).frame();
    }
    net.run(17_000);
    got
}

fn parent_reset(net: &mut Net, bss: u32) {
    let reset = ParentState { bss_epoch: bss, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(reset), true);
}

/// PLAN §8.1 M6 ruling 1: the parent's RESET closes DataSharing with the
/// last composed set (DS_CLOSE FINAL) ahead of the child's DISASSOC on its R
/// lane, and the child keeps every set up to it -- across the DISASSOC and
/// PARENT_STATE RESET -- until it has handed them all out. Before the fix the
/// DISASSOC came first (no DS_CLOSE for the child at all) and the child's
/// unconsumed sets were dropped with its DataSharing state.
#[test]
fn parent_reset_sends_final_set_before_deauth_and_child_keeps_its_sets() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    // the child trails: it takes no set for the last 6 frames (L = 3 here)
    for f in 0..30 {
        ds_frame(&mut net, [true, f < 24], [true, true]);
    }
    let newest = net.relay.ds_state(1).unwrap().0.unwrap();
    let held = net.c(1).ds.as_ref().unwrap().buffered();
    assert!(held >= 4, "the child holds unconsumed sets: {}", held);
    let _ = net.take(1);
    parent_reset(&mut net, 1);
    net.run(10_000);
    let recs = net.r_records(1);
    let close_at = recs.iter().position(|r| matches!(r, Record::DsClose(_)));
    let dis_at = recs.iter().position(|r| matches!(r, Record::Disassoc(_)));
    assert!(close_at.is_some(), "the child gets a DS_CLOSE: {:?}", recs.iter().map(|r| r.name()).collect::<Vec<_>>());
    assert!(dis_at.is_some(), "the child is deauthenticated");
    assert!(close_at < dis_at, "DS_CLOSE precedes the DISASSOC");
    let Record::DsClose(c) = &recs[close_at.unwrap()] else { unreachable!() };
    assert_eq!(c.reason, ds_close_reason::RESET);
    assert_eq!(c.final_n, Some(newest as u32), "final = the last composed set");
    assert_eq!(net.relay.counters.ds_close_final, 1);
    // the child still hands out every set up to the final one, in order
    let ds = net.c(1).ds.clone().expect("closing session kept across the deauth");
    assert_eq!(ds.final_n, Some(newest));
    let mut n = ds.next_deliver();
    while let Some(s) = net.c(1).ds_take_set() {
        assert_eq!(s.n as u64, n);
        n += 1;
    }
    assert_eq!(n, newest + 1, "every set up to the final one");
    net.c(1).frame();
    net.run(17_000);
    assert!(net.c(1).ds.is_none(), "forgotten once the final set is handed out and acked");
    assert_eq!(net.relay.counters.ds_drains_done, net.relay.counters.ds_drains);
}

/// The drain: sets the child lost just before the close are resent after it
/// (the closed session's ring is kept), so the child still gets every set up
/// to the final one; the drain ends when the child acks them all. Before
/// the fix the relay dropped the session's resend state at the close.
#[test]
fn sets_lost_before_the_close_are_resent_by_the_drain() {
    let mut net = Net::new(2, Net::cfg());
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    for _ in 0..12 {
        ds_frame(&mut net, [true, true], [true, true]);
    }
    let before = net.c(1).ds.as_ref().unwrap().recv_next();
    // the child's downlink fails for 5 frames: new sets (it keeps sending
    // inputs) and then the close and the deauth are lost on the way
    net.down_blocked[1] = true;
    for _ in 0..5 {
        ds_frame(&mut net, [true, false], [true, true]);
    }
    parent_reset(&mut net, 1);
    net.run(5_000);
    let newest = net.relay.ds_state_any(1).expect("drained ring");
    assert!(newest >= before + 3, "sets composed while the downlink was down: {} vs {}", newest, before);
    net.down_blocked[1] = false;
    let mut n_taken = 0u64;
    let mut last = None;
    for _ in 0..60 {
        while let Some(s) = net.c(1).ds_take_set() {
            last = Some(s.n as u64);
            n_taken += 1;
        }
        net.c(1).frame();
        net.run(17_000);
    }
    assert_eq!(last, Some(newest), "the child got every set up to the final one");
    assert!(n_taken >= newest - before + 1);
    assert!(net.relay.counters.ds_drains == 1, "one drain started");
    assert_eq!(net.relay.counters.ds_drains_done, 1, "the drain ended with every set acked");
    assert!(net.r_records(1).iter().any(|r| matches!(r, Record::Disassoc(_))), "deauth delivered too");
}

/// A halt (member lost) carries no final set and starts no drain: nothing
/// after it is guaranteed (the game's error path, unchanged).
#[test]
fn a_halt_carries_no_final_set() {
    // the native halt (K1 off; with K1 the leaving child becomes a statue)
    let mut cfg = Net::cfg();
    cfg.k1_statue = false;
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    let _ = net.take(1);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[1].1, aid: ids[1].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    net.run(10_000);
    let c = net.r_records(1).into_iter().find_map(|r| if let Record::DsClose(c) = r { Some(c) } else { None }).expect("halt");
    assert_eq!((c.reason, c.final_n), (ds_close_reason::HALTED, None));
    assert_eq!(net.relay.counters.ds_drains, 0);
    assert!(net.c(1).ds.is_none());
}

// ------------------------------------------------------------ M8 DS_SET recovery

/// A frame as a runner plays it: the parent takes a set and pushes an input
/// every frame; the child takes the next set it has and pushes its input
/// only when it took one (a station waiting for a set sends no new input,
/// so the relay composes at most about L sets past what it consumed).
fn ds_frame_real(net: &mut Net) {
    net.c(0).ds_take_set();
    let mut v = vec![0u8; 32];
    v[1..9].copy_from_slice(&(net.c(0).ds.as_ref().unwrap().next_input()).to_le_bytes());
    net.c(0).ds_push_input(v);
    net.c(0).frame();
    if net.c(1).ds_take_set().is_some() {
        let mut v = vec![1u8; 32];
        v[1..9].copy_from_slice(&(net.c(1).ds.as_ref().unwrap().next_input()).to_le_bytes());
        net.c(1).ds_push_input(v);
    }
    net.c(1).frame();
    net.run(17_000);
}

/// A 2-station room at L = 8 (the automatic L of the M5 G2 profile) with a
/// 25 ms uplink delay (so SRTT and the overdue/timer rules are not
/// instant): the child's downlink fails for `silent` frames, then comes
/// back; the stations keep their frame clock (one datagram per frame), the
/// child waits for sets. Returns (ms from the end of the silence until the
/// child holds every set composed in it, or None within 300 ms; the relay).
fn downlink_silence(mut cfg: RelayConfig, silent: usize) -> (Option<u64>, Relay) {
    cfg.l_policy = LPolicy::Fixed(8);
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    net.up_delay_us = 25_000;
    for _ in 0..30 {
        ds_frame(&mut net, [true, true], [true, true]);
    }
    let before = net.c(1).ds.as_ref().unwrap().recv_next();
    net.down_blocked[1] = true;
    for _ in 0..silent {
        ds_frame_real(&mut net);
    }
    let newest_lost = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(newest_lost >= before + 5, "sets composed in the silence: {} vs {}", newest_lost, before);
    net.down_blocked[1] = false;
    for ms in 0..300u64 {
        if ms % 17 == 0 {
            net.c(0).frame();
            net.c(1).frame();
        }
        net.step();
        net.now += 1_000;
        if net.c(1).ds.as_ref().unwrap().recv_next() > newest_lost {
            return (Some(ms), net.relay);
        }
    }
    (None, net.relay)
}

/// PLAN §8.1 M5 close item (carried to M8): a relay -> station silence longer
/// than the 4-set redundancy is repaired by the first datagram after it (the
/// fill carries every unacked set that fits), not one RTT later by a resend.
/// Before M8 (`--ds-recovery legacy`) the same datagram carries only the
/// newest 4 sets and the station is left with a hole.
#[test]
fn downlink_silence_longer_than_redundancy_is_repaired_by_the_next_datagram() {
    let (fast, relay) = downlink_silence(Net::cfg(), 10);
    eprintln!("fast: repaired after {:?} ms; kicks {} fill {}", fast, relay.counters.ds_arrival_kicks, relay.counters.ds_sets_fill);
    assert!(fast.map_or(false, |ms| ms <= 26), "repaired within 1.5 frames of the silence: {:?}", fast);
    assert!(relay.counters.ds_arrival_kicks > 0 && relay.counters.ds_resend_gap > 0);
    let mut legacy = Net::cfg();
    legacy.set_fill = false;
    legacy.ds_gap_kick_us = 0;
    legacy.ds_backoff_max_shift = 3;
    let (old, relay) = downlink_silence(legacy, 10);
    eprintln!("legacy: repaired after {:?} ms", old);
    assert!(old.map_or(true, |ms| ms >= 40), "legacy: one RTT or more ({:?})", old);
    assert_eq!(relay.counters.ds_sets_fill + relay.counters.ds_arrival_kicks, 0);
}

/// M8 fill alone (both kick rules off): while new sets keep flowing to a
/// station whose downlink was silent for longer than the 4-set redundancy,
/// the first datagram with a new set after the silence carries every set
/// it missed.
#[test]
fn fill_repairs_a_silence_while_new_sets_flow() {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::Fixed(8);
    cfg.ds_gap_kick_us = 0;
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    net.up_delay_us = 25_000;
    for _ in 0..30 {
        ds_frame(&mut net, [true, true], [true, true]);
    }
    let before = net.c(1).ds.as_ref().unwrap().recv_next();
    // the child still has sets buffered (L = 8) and keeps sending inputs
    net.down_blocked[1] = true;
    for _ in 0..6 {
        ds_frame(&mut net, [true, true], [true, true]);
    }
    let newest_lost = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(newest_lost >= before + 5);
    net.down_blocked[1] = false;
    let mut ms = 0u64;
    while net.c(1).ds.as_ref().unwrap().recv_next() <= newest_lost && ms < 300 {
        if ms % 17 == 0 {
            ds_frame_inputs_only(&mut net);
        }
        net.step();
        net.now += 1_000;
        ms += 1;
    }
    assert!(ms <= 18, "repaired by the next set datagram ({} ms)", ms);
    assert!(net.relay.counters.ds_sets_fill > 0);
    assert_eq!(net.relay.counters.ds_arrival_kicks + net.relay.counters.ds_gap_kicks, 0);
}

/// One frame's inputs of both stations without stepping time.
fn ds_frame_inputs_only(net: &mut Net) {
    for i in [0usize, 1] {
        net.c(i).ds_take_set();
        let mut v = vec![i as u8; 32];
        v[1..9].copy_from_slice(&(net.c(i).ds.as_ref().unwrap().next_input()).to_le_bytes());
        net.c(i).ds_push_input(v);
        net.c(i).frame();
    }
}

/// M8 gap rule: the first datagram from a station after >= ds_gap_kick_us of
/// silence on its uplink makes every unacked set due at once. Here the
/// child's downlink fails first (sets composed from the inputs it still
/// sends are lost), then both directions, during which it waits (no input,
/// no set taken); after it the child has nothing new to send, so no new set
/// is composed that could carry the fill -- only the gap rule (or one RTO /
/// overdue ack later) repairs the hole.
#[test]
fn uplink_gap_resends_every_unacked_set() {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::Fixed(8);
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    for _ in 0..20 {
        ds_frame(&mut net, [true, true], [true, true]);
    }
    let before = net.c(1).ds.as_ref().unwrap().recv_next();
    net.down_blocked[1] = true;
    for _ in 0..4 {
        ds_frame_real(&mut net);
    }
    let newest_lost = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(newest_lost >= before + 3, "sets composed while the downlink was down");
    net.blocked[1] = true;
    for _ in 0..5 {
        ds_frame(&mut net, [true, false], [true, false]);
    }
    net.blocked[1] = false;
    net.down_blocked[1] = false;
    let kicks = net.relay.counters.ds_gap_kicks;
    for ms in 0..40 {
        if ms % 17 == 0 {
            net.c(0).frame();
            net.c(1).frame();
        }
        net.step();
        net.now += 1_000;
        if net.relay.counters.ds_gap_kicks > kicks {
            break;
        }
    }
    assert!(net.relay.counters.ds_gap_kicks > kicks, "the gap was seen");
    assert!(net.relay.counters.ds_resend_gap > 0, "unacked sets resent on the gap");
    let got = net.c(1).ds.as_ref().unwrap().recv_next();
    assert!(got >= newest_lost + 1, "every set lost in the silence is at the child in the same step ({} vs {})", got, newest_lost);
}

// ------------------------------------------- M8 close-out ruling 2 (F3)

/// Two stations, 10 s of calm lobby (3 ms uplink), then DataSharing; during
/// the "match" the uplink has a 250 ms hold every 4 s for 60 s; then 70 s
/// calm, so the M5 rule's 60 s window holds no spike at the second
/// DS_OPEN. Returns (L at the first open, L at the second open, relay).
fn session_l_scenario(session: bool) -> (u32, u32, Net) {
    let mut cfg = Net::cfg();
    cfg.strict = false;
    cfg.l_policy = LPolicy::auto(9);
    cfg.l_session = session;
    let mut net = Net::new(2, cfg);
    net.up_delay_us = 3_000;
    net.start_parent(1);
    for _ in 0..(10_000 / 17) {
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x00FF);
    let l1 = net.c(0).ds.clone().expect("parent ds").l;
    let why1 = net.relay.counters.auto_l_why.clone();
    // the spiky match: 250 ms holds every 4 s
    for f in 0..(60_000 / 17) {
        net.up_delay_us = if f % 235 < 15 { 250_000 } else { 3_000 };
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 3_000;
    for _ in 0..(70_000 / 17) {
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 2, 1, 0x00FF);
    let l2 = net.c(0).ds.clone().expect("parent ds").l;
    eprintln!("session={} L1={} ({})\nL2={} ({})", session, l1, why1, l2, net.relay.counters.auto_l_why);
    (l1, l2, net)
}

#[test]
fn session_l_rechosen_at_every_ds_open_from_the_whole_session() {
    let (l1, l2, net) = session_l_scenario(true);
    // a calm short lobby: the native L (no added delay)
    assert_eq!(l1, 2, "{}", net.relay.counters.auto_l_why);
    // the second open remembers the spiky match although the last 60 s
    // were calm, and stays within this test's --l-max 9 (150 ms)
    assert!(l2 >= 6 && l2 <= 9, "L2 {} ({})", l2, net.relay.counters.auto_l_why);
    assert!(net.relay.counters.auto_l_why.starts_with("session policy"), "{}", net.relay.counters.auto_l_why);
    assert!(net.relay.counters.auto_l_why.contains("match 2 of this lobby room"), "{}", net.relay.counters.auto_l_why);
    let h = net.relay.session_history("SCN").expect("session history");
    assert_eq!(h.ds_opens, 2);
    assert!(h.slots[0].as_ref().unwrap().match_us > 100_000_000);
}

#[test]
fn session_l_legacy_switch_keeps_the_m5_rule() {
    let (l1, l2, net) = session_l_scenario(false);
    assert_eq!(l1, 2);
    // the M5 rule sees only the calm last 60 s
    assert!(l2 <= 3, "L2 {} ({})", l2, net.relay.counters.auto_l_why);
    assert!(net.relay.counters.auto_l_why.starts_with("legacy"), "{}", net.relay.counters.auto_l_why);
}

/// The lobby opens a new relay room per game under the same name: the
/// session history survives the old room's close and serves the new one.
#[test]
fn session_history_survives_the_next_game_room_of_the_same_lobby_room() {
    let (_, _, mut net) = session_l_scenario(true);
    let now = net.now;
    net.relay.close_room(now, 1);
    let members: Vec<(Ticket, u8, u8)> = (0..2u8)
        .map(|s| (Ticket::dev(SECRET, "SCN2", s), s, if s == 0 { 0 } else { 1 }))
        .collect();
    let id = net.relay.open_room(now, "SCN", &members, 600_000_000, true);
    let (l, why) = net.relay.session_rule_for(now + 5_000_000, id, &[0, 1]).expect("history kept");
    assert!(l >= 6 && l <= 9, "{} ({})", l, why);
    // another lobby room name has none
    let other = net.relay.open_room(now, "OTHER", &members[..0], 600_000_000, true);
    assert!(net.relay.session_rule_for(now, other, &[0, 1]).is_none());
}


// ------------------------------------------------------------------ K1

/// A BLT2-like 32-byte record for station `aid` and input `i`: TP idle,
/// keys `aid`, flag 0x09 (bit1 + message on every 7th input of the parent),
/// the same RNG word on every station (lockstep).
fn k1_rec(aid: u8, i: u64) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[8] = aid + 1;
    v[0x0A] = if aid == 0 && i % 7 == 0 { 0x0B } else { 0x09 };
    v[0x0B] = if aid == 0 { 0x07 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
    if v[0x0A] & 2 != 0 {
        for k in 0..16 {
            v[0x10 + k] = 0xC0 + k as u8;
        }
    }
    v
}

/// One frame of the live stations `live`: take a set, push the next input.
fn k1_frame(net: &mut Net, live: &[usize], aids: &[u8], sets: &mut Vec<(usize, DsSet)>) {
    for (k, &i) in live.iter().enumerate() {
        // the game builds its next record only after a successful Step
        if let Some(set) = net.c(i).ds_take_set() {
            sets.push((i, set));
            if let Some(ds) = net.c(i).ds.as_ref() {
                let n = ds.next_input();
                let rec = k1_rec(aids[k], n);
                net.c(i).ds_push_input(rec);
            }
        }
        net.c(i).frame();
    }
    net.run(17_000);
}

fn k1_net() -> (Net, Vec<(u8, u32)>) {
    k1_net_cfg(|_| {})
}

fn k1_net_cfg(f: impl FnOnce(&mut RelayConfig)) -> (Net, Vec<(u8, u32)>) {
    let mut cfg = Net::cfg();
    cfg.k1_statue = true;
    // as in production, STALLED (0.5 s) comes before the K1 drop
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    f(&mut cfg);
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    ds_open(&mut net, 1, 1, 0x00FF);
    (net, ids)
}

/// K1: a child silent during a running match becomes a statue: the parent
/// gets no DISASSOC (a RESUMED instead of the STALLED it had), the member
/// set and every set's recv bitmap stay the same, the statue's slot carries
/// the parent's RNG word / message bits of the same set, first with the
/// touch released, and every later WM_ROUND is answered for it at once.
#[test]
fn k1_silent_child_becomes_statue_and_sets_continue() {
    let (mut net, ids) = k1_net();
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..20 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    let before = net.relay.ds_state(1).unwrap().0.unwrap();
    let _ = net.take(0);
    net.blocked[2] = true;
    // 0.7 s K1 drop + margin: the sequencer stalls, then resumes
    for _ in 0..70 {
        k1_frame(&mut net, &[0, 1], &aids[..2], &mut sets);
    }
    let after = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(after > before + 15, "sets continue after the statue: {} -> {}", before, after);
    assert_eq!(net.relay.counters.k1_statues, 1);
    assert_eq!(net.relay.counters.ds_halted, 0);
    let r0 = net.r_records(0);
    assert!(!r0.iter().any(|x| matches!(x, Record::Disassoc(_))), "no DISASSOC to the parent");
    assert!(!r0.iter().any(|x| matches!(x, Record::DsClose(_))), "no DS_CLOSE");
    assert!(r0.iter().any(|x| matches!(x, Record::MemberEvent(m) if m.slot == 2 && m.event == member_event::STALLED)));
    assert!(r0.iter().any(|x| matches!(x, Record::MemberEvent(m) if m.slot == 2 && m.event == member_event::RESUMED && m.aid == aids[2])));
    // every set after the statue still holds all three members
    let sa = aids[2] as usize;
    let mut statue_recs = 0;
    let mut released = 0;
    for (_, set) in sets.iter().filter(|(i, _)| *i == 1) {
        assert_eq!(set.recv_bitmap.count_ones(), if set.n < 3 { 0 } else { 3 }, "set {}", set.n);
        if set.n < 3 {
            continue;
        }
        let host = set.slot(0).unwrap().to_vec();
        let st = set.slot(sa as u8).unwrap();
        if st[8] == 0 {
            // a statue record (the real one had keys aid+1)
            statue_recs += 1;
            assert_eq!(&st[0x0C..0x10], &host[0x0C..0x10], "RNG word of set {}", set.n);
            assert_eq!(st[0x0A] & 0x06, host[0x0A] & 0x06);
            assert_eq!(st[0x0B], 0);
            if host[0x0A] & 2 != 0 {
                assert_eq!(&st[0x10..0x20], &host[0x10..0x20]);
            }
            if st[0x0A] & 1 != 0 {
                released += 1;
                assert_eq!(&st[0..8], &[0, 0, 0, 0, 0, 0, 3, 0]);
            } else {
                assert_eq!(&st[0..8], &[0u8; 8]);
            }
        }
    }
    assert!(statue_recs > 10, "statue records seen: {}", statue_recs);
    assert_eq!(released, blt2_net::dsseq::K1_RELEASE_RECORDS);
    // WM_ROUNDs: the statue is answered at once, with an empty reply
    let _ = net.take(0);
    for r in 1..=5u32 {
        parent_round(&mut net, 1, 100 + r);
        net.run(3_000);
    }
    let reps: Vec<WmReply> = net
        .r_records(0)
        .into_iter()
        .filter_map(|x| if let Record::WmReply(w) = x { Some(w) } else { None })
        .filter(|w| w.aid == aids[2])
        .collect();
    assert_eq!(reps.iter().map(|w| w.round).collect::<Vec<_>>(), vec![101, 102, 103, 104, 105]);
    assert!(reps.iter().all(|w| w.pkts.is_empty() && w.assoc_epoch == ids[1].1));
    assert_eq!(net.relay.counters.k1_ghost_replies, 5);
    let snap = net.relay.snapshot();
    assert_eq!(snap.per_room[0].k1_statues, 1 << aids[2]);
    assert_eq!(snap.per_room[0].k1_statue_slots, vec![2]);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i2_asserts + snap.counters.i3_asserts, 0);
}

/// K1-RACE (v2.2 polish 1): rounds the child had not answered when it became
/// a statue are answered at once with an empty reply, queued before the
/// RESUMED that undoes its STALLED. Before, only later rounds were answered:
/// the host's round in flight then waited T_gate (500 ms) for the statue, and
/// 4.5 s of K1 drop + 0.5 s passed the game's 5 s mpLifeTime, which ended the
/// match for everybody. At most the newest K1_CATCHUP_ROUNDS rounds are
/// answered (layer A has at most W <= 32 rounds in flight; older ones have
/// completed with a null entry for the stalled child).
#[test]
fn k1_statue_answers_its_outstanding_rounds_at_once() {
    use blt2_net::relay::K1_CATCHUP_ROUNDS;
    let (mut net, ids) = k1_net();
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    let _ = net.take(0);
    net.blocked[2] = true;
    // the host keeps polling while the child is silent: 40 rounds fanned out
    // to it, none answered (the newest one is the host's round in flight)
    let n_out = 40u32;
    for r in 1..=n_out {
        parent_round(&mut net, 1, 100 + r);
        net.run(1_000);
    }
    for _ in 0..70 {
        k1_frame(&mut net, &[0, 1], &aids[..2], &mut sets);
    }
    assert_eq!(net.relay.counters.k1_statues, 1);
    let r0 = net.r_records(0);
    let resumed = r0
        .iter()
        .position(|x| matches!(x, Record::MemberEvent(m) if m.slot == 2 && m.event == member_event::RESUMED))
        .expect("RESUMED for the statue");
    let reps: Vec<(usize, &WmReply)> = r0
        .iter()
        .enumerate()
        .filter_map(|(i, x)| if let Record::WmReply(w) = x { Some((i, w)) } else { None })
        .filter(|(_, w)| w.aid == aids[2])
        .collect();
    let first = 100 + n_out - K1_CATCHUP_ROUNDS + 1;
    assert_eq!(
        reps.iter().map(|(_, w)| w.round).collect::<Vec<_>>(),
        (first..=100 + n_out).collect::<Vec<_>>(),
        "the statue's outstanding rounds (the newest {})",
        K1_CATCHUP_ROUNDS
    );
    assert!(reps.iter().all(|(_, w)| w.pkts.is_empty() && w.assoc_epoch == ids[1].1));
    assert!(reps.iter().all(|(i, _)| *i < resumed), "replies before the RESUMED");
    // later rounds: answered once each, as before
    parent_round(&mut net, 1, 100 + n_out + 1);
    net.run(3_000);
    let later: Vec<u32> = net
        .r_records(0)
        .into_iter()
        .filter_map(|x| if let Record::WmReply(w) = x { Some(w) } else { None })
        .filter(|w| w.aid == aids[2])
        .map(|w| w.round)
        .collect();
    assert_eq!(later, vec![100 + n_out + 1]);
    assert_eq!(net.relay.counters.k1_ghost_replies, K1_CATCHUP_ROUNDS as u64 + 1);

    // the same through the child's own DISASSOC (it quit with a round
    // outstanding): that round is answered at once too
    let (mut net, ids) = k1_net();
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    let _ = net.take(0);
    parent_round(&mut net, 1, 200);
    net.run(3_000);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[1].1, aid: ids[1].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    net.run(5_000);
    assert_eq!(net.relay.counters.k1_statues, 1);
    let rounds: Vec<u32> = net
        .r_records(0)
        .into_iter()
        .filter_map(|x| if let Record::WmReply(w) = x { Some(w) } else { None })
        .filter(|w| w.aid == aids[2])
        .map(|w| w.round)
        .collect();
    assert_eq!(rounds, vec![200]);
}

/// K1: the statue's station never comes back into that match (its slot's
/// ASSOC_REQ is refused); the parent's RESET (quit to the lobby) removes
/// the statue without telling anybody, and the slot may join the next BSS.
#[test]
fn k1_statue_slot_refused_then_removed_by_reset() {
    let (mut net, ids) = k1_net();
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    net.blocked[2] = true;
    for _ in 0..60 {
        k1_frame(&mut net, &[0, 1], &aids[..2], &mut sets);
    }
    assert_eq!(net.relay.counters.k1_statues, 1);
    // the station restarts (new session, same slot) and tries to associate
    net.blocked[2] = false;
    net.clients[2] = Some(client(2, 0x900, 99));
    net.addrs[2] = addr(2, 7);
    net.run(50_000);
    assert!(net.c(2).is_established());
    net.assoc_req(2, 1, 9);
    net.run(10_000);
    let r2 = net.r_records(2);
    assert!(r2.iter().any(|x| matches!(x, Record::AssocResp(a) if a.result == assoc_result::REFUSED)), "{:?}", r2);
    assert_eq!(net.relay.counters.k1_assoc_refused, 1);
    // its stale replies / inputs are not taken for the statue
    assert_eq!(net.relay.counters.k1_statues, 1);
    // quit to the lobby: RESET removes the statue
    let _ = net.take(0);
    parent_reset(&mut net, 1);
    net.run(20_000);
    assert_eq!(net.relay.counters.k1_statues_removed, 1);
    assert!(!net.r_records(2).iter().any(|x| matches!(x, Record::Disassoc(_))), "nothing for the new session");
    assert_eq!(net.relay.snapshot().per_room[0].k1_statues, 0);
    // next BSS: the slot associates normally
    net.start_parent(2);
    let mut used = vec![];
    let again = associate(&mut net, &[2], 2, &mut used);
    assert!(again[0].0 >= 1);
}

/// K1 leaves the host's loss native: the children lose the parent and the
/// running session closes (no statue for the parent).
#[test]
fn k1_parent_loss_still_ends_the_match() {
    // V3-HOSTMIG (plan stage 2): pinned to the native path; the host statue
    // is covered by the hm_* scenarios below
    let (mut net, ids) = k1_net_cfg(|c| c.host_statue = false);
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    let _ = net.take(1);
    net.blocked[0] = true;
    for _ in 0..80 {
        k1_frame(&mut net, &[1, 2], &aids[1..], &mut sets);
    }
    let r1 = net.r_records(1);
    // as before K1: the children lose the parent (PARENT_STATE LOST; their
    // association and DataSharing state go with it) and the room's
    // DataSharing session is closed
    assert!(r1.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::LOST)));
    assert!(net.relay.ds_state(1).is_none());
    assert_eq!(net.relay.counters.ds_halted, 1);
    assert_eq!(net.relay.counters.k1_statues, 0);
}

/// K1: a child's own DISASSOC during the match (it quit / errored out) makes
/// a statue as well; a second child lost later becomes a second statue and
/// the parent alone keeps the session going.
#[test]
fn k1_child_disassoc_and_second_loss_make_statues() {
    let (mut net, ids) = k1_net();
    let aids = [0u8, ids[0].0, ids[1].0];
    let mut sets = Vec::new();
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1, 2], &aids, &mut sets);
    }
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: ids[1].1, aid: ids[1].0, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    net.run(5_000);
    assert_eq!(net.relay.counters.k1_statues, 1);
    for _ in 0..10 {
        k1_frame(&mut net, &[0, 1], &aids[..2], &mut sets);
    }
    net.blocked[1] = true;
    for _ in 0..70 {
        k1_frame(&mut net, &[0], &aids[..1], &mut sets);
    }
    assert_eq!(net.relay.counters.k1_statues, 2);
    let before = net.relay.ds_state(1).unwrap().0.unwrap();
    for _ in 0..10 {
        k1_frame(&mut net, &[0], &aids[..1], &mut sets);
    }
    assert!(net.relay.ds_state(1).unwrap().0.unwrap() >= before + 9);
    assert!(!net.r_records(0).iter().any(|x| matches!(x, Record::Disassoc(_))));
    assert_eq!(net.relay.counters.ds_halted, 0);
}

/// K1 applies only to a running match: a child lost in the lobby (no
/// DataSharing) still reaches the parent as a DISASSOC at T_drop.
#[test]
fn k1_does_not_touch_the_lobby() {
    let mut cfg = Net::cfg();
    cfg.k1_statue = true;
    cfg.t_drop_us = 300_000;
    cfg.k1_drop_us = 100_000;
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1, 2], 1, &mut used);
    net.blocked[2] = true;
    for i in 0..12 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
        if i == 9 {
            // 0.17 s: past the K1 drop, before T_drop
            assert_eq!(net.relay.counters.sessions_timeout, 0);
        }
    }
    for _ in 0..12 {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    let r = net.r_records(0);
    assert!(r.iter().any(|x| matches!(x, Record::Disassoc(d) if d.aid == ids[1].0)));
    assert_eq!(net.relay.counters.k1_statues, 0);
}

// ------------------------------------------------- U3I-7 mid-session L raise

/// A BLT2-like record of station `aid`, input `i`: idle TP, `keys`, flag
/// 0x09, the same RNG word on every station, and (aid, i) at +0x10 so the
/// stream can be checked for I3.
fn lr_rec(aid: u8, i: u64, keys: u16) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[8..10].copy_from_slice(&keys.to_le_bytes());
    v[0x0A] = 0x09;
    v[0x0C..0x10].copy_from_slice(&((i as u32).wrapping_mul(0x9E37_79B9)).to_le_bytes());
    v[0x10] = aid;
    v[0x11..0x19].copy_from_slice(&i.to_le_bytes());
    v
}

struct LrRun {
    net: Net,
    /// L of the DS_OPEN (both stations' DS_OPEN carry it)
    l_open: u32,
    /// every set each station consumed, in order
    sets: Vec<Vec<DsSet>>,
    /// per second of the match: ticks of station 0
    ticks_per_s: Vec<u32>,
}

/// Two stations: 10 s of calm in-game lobby (3 ms uplink), DataSharing
/// opens (the automatic L sees only the calm lobby), then `match_s` of
/// match in which, with `spiky`, the uplink holds everything for ~90 ms
/// every 30 frames (an AWDL-like Wi-Fi pattern, U3I-7: stall runs of 3-7
/// frames at a small L). Each station consumes at most one set per frame
/// and builds its next record only after a consumed set (the game);
/// `keys(i)` are both stations' keys of input i.
fn lr_run(cfg: RelayConfig, spiky: bool, match_s: u64, keys: &dyn Fn(u64) -> u16) -> LrRun {
    let mut net = Net::new(2, cfg);
    net.up_delay_us = 3_000;
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let aids = [0u8, ids[0].0];
    for _ in 0..(10_000 / 17) {
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x00FF);
    let l_open = net.c(0).ds.clone().expect("parent ds").l;
    assert_eq!(net.c(1).ds.clone().expect("child ds").l, l_open);
    let mut sets = vec![Vec::new(), Vec::new()];
    let mut ticks_per_s = Vec::new();
    let frames = match_s * 1000 / 17;
    let mut ticks = 0u32;
    for f in 0..frames {
        net.up_delay_us = if spiky && f % 30 < 5 { 90_000 } else { 3_000 };
        for st in 0..2usize {
            if let Some(set) = net.c(st).ds_take_set() {
                if st == 0 {
                    ticks += 1;
                }
                sets[st].push(set);
                let n = net.c(st).ds.as_ref().unwrap().next_input();
                let r = lr_rec(aids[st], n, keys(n));
                net.c(st).ds_push_input(r);
            }
            net.c(st).frame();
        }
        net.run(17_000);
        if (f + 1) % 59 == 0 {
            ticks_per_s.push(ticks);
            ticks = 0;
        }
    }
    LrRun { net, l_open, sets, ticks_per_s }
}

/// The live mode (the 21 Oct raise, kept unchanged but no longer the
/// default: PLAN §8.1 ruling 53).
fn lr_cfg() -> RelayConfig {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(9);
    cfg.l_adapt = LAdapt::Live;
    cfg.evlog = true;
    cfg
}

/// Both stations saw the same stream; each member's records appear in
/// input order exactly once (I3); returns the all-absent sets after the
/// start sets (the raises) and, per set with records, the lag n - i.
fn lr_check_stream(r: &LrRun) -> (Vec<u64>, Vec<(u64, u64)>) {
    let common = r.sets[0].len().min(r.sets[1].len());
    for k in 0..common {
        let (a, b) = (&r.sets[0][k], &r.sets[1][k]);
        assert_eq!((a.n, a.recv_bitmap, &a.data), (b.n, b.recv_bitmap, &b.data), "I4 at set {}", a.n);
    }
    let mut absent = Vec::new();
    let mut lags = Vec::new();
    let mut last: [Option<u64>; 8] = [None; 8];
    for (k, set) in r.sets[0].iter().enumerate() {
        assert_eq!(set.n as usize, k, "consecutive sets");
        if set.recv_bitmap == 0 {
            if set.n as u32 >= r.l_open {
                absent.push(set.n as u64);
            }
            continue;
        }
        assert_eq!(set.recv_bitmap, 0x03, "never a partial set (I2)");
        for rec in set.data.chunks(32) {
            let aid = rec[0x10];
            let i = u64::from_le_bytes(rec[0x11..0x19].try_into().unwrap());
            assert_eq!(last[aid as usize].map_or(0, |x| x + 1), i, "I3: aid {} in set {}", aid, set.n);
            last[aid as usize] = Some(i);
            if aid == 0 {
                lags.push((set.n as u64, set.n as u64 - i));
            }
        }
    }
    (absent, lags)
}

/// U3I-7: a calm lobby gives a small L; the match then turns spiky and
/// runs well below real time; the relay measures it, raises L inside the
/// session at an idle point (session rule: up to 9), and the match runs at
/// real time again. The stream stays identical, complete and in order at
/// both stations; the absent sets are exactly the raise.
#[test]
fn l_raise_inside_the_session_restores_real_time_on_a_spiky_link() {
    let mut r = lr_run(lr_cfg(), true, 60, &|i| if i % 40 < 12 { 0x10 } else { 0 });
    let c = &r.net.relay.counters;
    eprintln!("L open {} | ticks/s {:?} | {:?}", r.l_open, r.ticks_per_s, c.l_adapt);
    assert!(r.l_open <= 3, "a calm lobby: small L ({})", c.auto_l_why);
    assert_eq!(c.l_adapt.raises, 1, "{:?}", c.l_adapt);
    assert!(c.l_adapt.ratio_min < 0.95, "the spiky match ran slow before the raise: {:?}", c.l_adapt);
    let to = c.l_adapt.l_last;
    assert!(to > r.l_open + 1 && to <= 9, "raised to the session rule's L, within the ceiling: {}", to);
    assert_eq!(r.net.relay.ds_state(1).unwrap().2, to);
    assert_eq!(r.net.relay.ds_state(1).unwrap().1.total(), 0);
    let (absent, lags) = lr_check_stream(&r);
    assert_eq!(absent.len() as u32, to - r.l_open, "one absent set per step of the raise: {:?}", absent);
    assert!(absent.windows(2).all(|w| w[1] == w[0] + 1), "inserted together: {:?}", absent);
    // the lag of the stream (set n carries input n - L) is L_open before the
    // raise and the new L after it
    let at = absent[0];
    assert!(lags.iter().all(|(n, lag)| if *n < at { *lag == r.l_open as u64 } else { *lag == to as u64 }));
    // inserted at an idle point: the set before carries no keys
    let before = &r.sets[0][at as usize - 1];
    assert!(before.data.chunks(32).all(|x| x[8] == 0 && x[9] == 0));
    // slow before, real time after (the last 15 s)
    let early: u32 = r.ticks_per_s[5..12].iter().sum::<u32>() / 7;
    let late: u32 = r.ticks_per_s[r.ticks_per_s.len() - 15..].iter().sum::<u32>() / 15;
    assert!(early <= 55, "ticks/s before the raise {}", early);
    assert!(late >= 58, "ticks/s after the raise {}", late);
    // the event log has the raise
    let evs = r.net.relay.evlog.take().0;
    let e: Vec<_> = evs.iter().filter(|e| e.ev == "l_change").collect();
    assert_eq!(e.len(), 1);
    assert_eq!(e[0].f.iter().find(|(k, _)| *k == "mode").unwrap().1, "live");
}

/// Without the session rule (`--l-policy legacy`) each window below 98 %
/// raises by one; the raises stop where the link is covered.
#[test]
fn l_raise_steps_by_one_without_the_session_rule() {
    let mut cfg = lr_cfg();
    cfg.l_session = false;
    let r = lr_run(cfg, true, 200, &|_| 0);
    let c = &r.net.relay.counters;
    eprintln!("L open {} | ticks/s {:?} | {:?}", r.l_open, r.ticks_per_s, c.l_adapt);
    assert!(c.l_adapt.raises >= 2, "{:?}", c.l_adapt);
    assert_eq!(c.l_adapt.sets, c.l_adapt.raises, "+1 per raise");
    let (absent, _) = lr_check_stream(&r);
    assert_eq!(absent.len() as u64, c.l_adapt.raises);
    assert!(c.l_adapt.ratio_last >= 0.98, "covered at the end: {:?}", c.l_adapt);
    assert!(c.l_adapt.l_last <= 9);
}

/// A link that keeps real time is never touched (windows measured, none
/// below 98 %, no absent set); a fixed L, the mode off and a session with
/// keys always held (never an idle point) never raise.
#[test]
fn l_raise_leaves_good_links_fixed_l_and_busy_records_alone() {
    let r = lr_run(lr_cfg(), false, 50, &|_| 0);
    let c = &r.net.relay.counters.l_adapt;
    assert!(c.windows >= 10, "{:?}", c);
    assert_eq!((c.wanted, c.raises), (0, 0), "{:?}", c);
    assert!(c.ratio_min >= 0.98, "{:?}", c);
    assert!(lr_check_stream(&r).0.is_empty());

    let mut cfg = lr_cfg();
    cfg.l_policy = LPolicy::Fixed(2);
    let r = lr_run(cfg, true, 50, &|_| 0);
    assert_eq!(r.net.relay.counters.l_adapt.windows, 0);
    assert!(lr_check_stream(&r).0.is_empty());

    let mut cfg = lr_cfg();
    cfg.l_adapt = LAdapt::Off;
    let r = lr_run(cfg, true, 50, &|_| 0);
    assert_eq!(r.net.relay.counters.l_adapt.windows, 0);
    assert!(lr_check_stream(&r).0.is_empty());

    let r = lr_run(lr_cfg(), true, 50, &|_| 0x40);
    let c = &r.net.relay.counters.l_adapt;
    assert!(c.wanted >= 1, "{:?}", c);
    assert_eq!(c.raises, 0, "no idle point, no raise: {:?}", c);
    assert!(lr_check_stream(&r).0.is_empty());
}

/// A station that is simply slower than 60 Hz (one Step every 20 ms, a
/// calm link) slows the match, but its inputs never arrive in bursts: a
/// larger L would not make it faster, so L stays.
#[test]
fn l_raise_leaves_a_cpu_bound_station_alone() {
    let mut net = Net::new(2, lr_cfg());
    net.up_delay_us = 3_000;
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let aids = [0u8, ids[0].0];
    for _ in 0..(10_000 / 17) {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x00FF);
    // 50 s: station 0 steps every 17 ms, station 1 every 20 ms
    let mut next = [net.now, net.now];
    let end = net.now + 50_000_000;
    while net.now < end {
        for st in 0..2usize {
            if net.now >= next[st] {
                next[st] += if st == 0 { 17_000 } else { 20_000 };
                if net.c(st).ds_take_set().is_some() {
                    let n = net.c(st).ds.as_ref().unwrap().next_input();
                    net.c(st).ds_push_input(lr_rec(aids[st], n, 0));
                }
                net.c(st).frame();
            }
        }
        net.step();
        net.now += 1_000;
    }
    let c = &net.relay.counters.l_adapt;
    eprintln!("{:?}", c);
    assert!(c.ratio_last < 0.9, "the match runs at the slow station's pace: {:?}", c);
    assert!(c.slow_no_bursts >= 5, "{:?}", c);
    assert_eq!((c.wanted, c.raises), (0, 0), "{:?}", c);
    assert_eq!(net.relay.ds_state(1).unwrap().2, net.c(0).ds.clone().unwrap().l);
}

/// The game's own pauses are not the link: on a calm link whose uplink
/// still delays an input by 20 ms now and then (absorbed: a burst, no
/// stall), station 1 stops stepping for 9 frames every 5 s (as the real
/// game does for ~11 frames at a round transition). The 10-s windows would
/// read ~0.97 with bursts in them; a pause gives nothing back (no burst
/// follows it, LR_RELEASE_SETS), so it is not counted and L stays.
#[test]
fn l_raise_ignores_the_games_own_pauses() {
    let mut net = Net::new(2, lr_cfg());
    net.up_delay_us = 3_000;
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let aids = [0u8, ids[0].0];
    for _ in 0..(10_000 / 17) {
        net.c(0).frame();
        net.c(1).frame();
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x00FF);
    let l_open = net.c(0).ds.clone().unwrap().l;
    let mut ticks = 0u64;
    let frames = 60_000 / 17;
    for f in 0..frames {
        net.up_delay_us = if f % 20 == 7 { 23_000 } else { 3_000 };
        let paused = f % 300 >= 100 && f % 300 < 109;
        for st in 0..2usize {
            if st == 1 && paused {
                net.c(st).frame();
                continue;
            }
            if net.c(st).ds_take_set().is_some() {
                if st == 0 {
                    ticks += 1;
                }
                let n = net.c(st).ds.as_ref().unwrap().next_input();
                net.c(st).ds_push_input(lr_rec(aids[st], n, 0));
            }
            net.c(st).frame();
        }
        net.run(17_000);
    }
    let c = &net.relay.counters.l_adapt;
    eprintln!("ticks {} of {} frames | {:?}", ticks, frames, c);
    assert!((ticks as f64) < frames as f64 * 0.98, "the pauses cost ticks: {} of {}", ticks, frames);
    assert!(c.windows >= 20, "{:?}", c);
    assert_eq!((c.wanted, c.raises), (0, 0), "{:?}", c);
    assert!(c.ratio_min >= 0.98, "{:?}", c);
    assert_eq!(net.relay.ds_state(1).unwrap().2, l_open);
}

// ------------------------------------- U3I-7 ruling 53: measure; round mode

/// One station's view of a [`rd_run`]: every set it consumed, and the keys
/// of every input it produced.
struct RdRun {
    net: Net,
    l_open: u32,
    sets: Vec<Vec<DsSet>>,
    keys: Vec<std::collections::BTreeMap<u64, u16>>,
    /// per round: (ticks of station 0, frames)
    ticks: Vec<(u32, u32)>,
}

/// Two stations, a calm 10-s in-game lobby, DataSharing, then rounds of
/// `play` frames each followed by the game's own pause between rounds
/// (`pause` frames in which neither station steps DataSharing). In a spiky
/// round (`spiky[r]`) the uplink holds everything for ~90 ms every 30
/// frames. Frames are paced at the DS frame rate (16/17 ms), so a calm
/// round runs at real time. Keys are held now and then during play, never
/// in the first 30 or the last 60 frames of a round (the game's idle
/// stretches around a round boundary). The parent's RESET ends the session
/// (DS_CLOSE, the `tick_match` summary).
fn rd_run(cfg: RelayConfig, spiky: &[bool], play: u64, pause: u64) -> RdRun {
    let mut net = Net::new(2, cfg);
    net.up_delay_us = 3_000;
    net.start_parent(1);
    let mut used = vec![];
    let ids = associate(&mut net, &[1], 1, &mut used);
    let aids = [0u8, ids[0].0];
    for _ in 0..(10_000 / 17) {
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    ds_open(&mut net, 1, 1, 0x00FF);
    let l_open = net.c(0).ds.clone().expect("parent ds").l;
    let mut sets = vec![Vec::new(), Vec::new()];
    let mut keys = vec![std::collections::BTreeMap::new(), std::collections::BTreeMap::new()];
    let mut ticks = Vec::new();
    let t0 = net.now;
    let fus = 1e6 / blt2_net::DS_FRAME_HZ;
    let mut k = 0u64;
    let mut next_frame = |net: &mut Net| {
        k += 1;
        let end = t0 + ((k as f64 * fus) / 1000.0).round() as u64 * 1000;
        if end > net.now {
            net.run(end - net.now);
        }
    };
    for &sp in spiky {
        let mut t = 0u32;
        for f in 0..play {
            net.up_delay_us = if sp && f % 30 < 5 { 90_000 } else { 3_000 };
            let held = f >= 30 && f + 60 < play && f % 40 < 12;
            for st in 0..2usize {
                if let Some(set) = net.c(st).ds_take_set() {
                    if st == 0 {
                        t += 1;
                    }
                    sets[st].push(set);
                    let n = net.c(st).ds.as_ref().unwrap().next_input();
                    let kk = if held { 0x10 } else { 0 };
                    keys[st].insert(n, kk);
                    net.c(st).ds_push_input(lr_rec(aids[st], n, kk));
                }
                net.c(st).frame();
            }
            next_frame(&mut net);
        }
        net.up_delay_us = 3_000;
        for _ in 0..pause {
            for st in 0..2usize {
                net.c(st).frame();
            }
            next_frame(&mut net);
        }
        ticks.push((t, play as u32));
    }
    parent_reset(&mut net, 1);
    net.run(50_000);
    RdRun { net, l_open, sets, keys, ticks }
}

/// Both stations saw the same stream (I4), consecutive; each member's
/// records come in input order, exactly once, except whole inputs left out
/// by a lowering, which were idle. Returns (all-absent sets after the start
/// sets, inputs left out per aid).
fn rd_check_stream(r: &RdRun) -> (Vec<u64>, [Vec<u64>; 2]) {
    let common = r.sets[0].len().min(r.sets[1].len());
    assert!(common > 1000, "{}", common);
    for k in 0..common {
        let (a, b) = (&r.sets[0][k], &r.sets[1][k]);
        assert_eq!((a.n, a.recv_bitmap, &a.data), (b.n, b.recv_bitmap, &b.data), "I4 at set {}", a.n);
    }
    let mut absent = Vec::new();
    let mut last: [Option<u64>; 8] = [None; 8];
    let mut left_out: [Vec<u64>; 2] = [Vec::new(), Vec::new()];
    for (k, set) in r.sets[0].iter().enumerate() {
        assert_eq!(set.n as usize, k, "consecutive sets");
        if set.recv_bitmap == 0 {
            if set.n as u32 >= r.l_open {
                absent.push(set.n as u64);
            }
            continue;
        }
        assert_eq!(set.recv_bitmap, 0x03, "never a partial set (I2)");
        for (st, rec) in set.data.chunks(32).enumerate() {
            let aid = rec[0x10];
            let i = u64::from_le_bytes(rec[0x11..0x19].try_into().unwrap());
            let want = last[aid as usize].map_or(0, |x| x + 1);
            assert!(i >= want, "I3: aid {} input {} twice or late in set {}", aid, i, set.n);
            for x in want..i {
                left_out[st].push(x);
                assert_eq!(r.keys[st].get(&x).copied(), Some(0), "aid {}: left-out input {} was idle", aid, x);
            }
            assert_eq!(u16::from_le_bytes([rec[8], rec[9]]), r.keys[st][&i], "the input's own keys");
            last[aid as usize] = Some(i);
        }
    }
    (absent, left_out)
}

fn ev_field<'a>(e: &'a blt2_net::evlog::Ev, k: &str) -> &'a serde_json::Value {
    &e.f.iter().find(|(x, _)| *x == k).unwrap_or_else(|| panic!("{} has no {}", e.ev, k)).1
}

fn rd_cfg(mode: LAdapt) -> RelayConfig {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(9);
    cfg.l_adapt = mode;
    cfg.evlog = true;
    cfg
}

const RD_SCHEDULE: [bool; 8] = [true, true, true, true, false, false, false, false];

/// Ruling 53 default (`off`): a calm lobby gives L = 2, then four spiky and
/// four calm rounds. L never changes, nothing is inserted or left out; the
/// relay writes a `tick_ratio` line per 10-s window (the spiky ones well
/// below real time), a `tick_round` line per round with what the round mode
/// would do, and the `tick_match` summary at the close.
#[test]
fn ladapt_off_measures_and_never_changes_l() {
    let mut r = rd_run(rd_cfg(LAdapt::Off), &RD_SCHEDULE, 900, 50);
    let c = r.net.relay.counters.clone();
    eprintln!("L open {} | ticks {:?} | {:?} | {:?}", r.l_open, r.ticks, c.tick, c.l_adapt);
    assert_eq!(r.l_open, 2, "{}", c.auto_l_why);
    let (absent, left) = rd_check_stream(&r);
    assert!(absent.is_empty() && left[0].is_empty() && left[1].is_empty());
    assert_eq!((c.l_adapt.raises, c.l_adapt.lowers), (0, 0));
    // spiky rounds ran slow, calm ones at real time
    assert!(r.ticks[1].0 < r.ticks[1].1 * 90 / 100, "{:?}", r.ticks);
    assert!(r.ticks[6].0 + 2 >= r.ticks[6].1, "{:?}", r.ticks);
    let evs = r.net.relay.evlog.take().0;
    let of = |k: &str| evs.iter().filter(|e| e.ev == k).collect::<Vec<_>>();
    assert!(of("l_change").is_empty());
    let w = of("tick_ratio");
    assert!(w.len() >= 12, "one per 10 s (127 s of match): {}", w.len());
    assert!(w.iter().all(|e| ev_field(e, "l") == 2));
    let slow = w.iter().filter(|e| ev_field(e, "ratio").as_f64().map_or(false, |x| x < 0.9)).count();
    let calm = w.iter().filter(|e| ev_field(e, "ratio").as_f64().map_or(false, |x| x >= 0.995)).count();
    assert!(slow >= 4 && calm >= 4, "slow {} calm {}", slow, calm);
    let rounds = of("tick_round");
    assert_eq!(rounds.len(), 8, "one per round boundary");
    assert!(rounds[..4].iter().all(|e| ev_field(e, "verdict") == "up" && ev_field(e, "mode") == "off"));
    // at L = 2 a calm round has no step down
    assert!(rounds[4..].iter().all(|e| ev_field(e, "verdict") == "stay"));
    let m = of("tick_match");
    assert_eq!(m.len(), 1);
    assert!(ev_field(m[0], "min").as_f64().unwrap() < 0.9);
    assert!(ev_field(m[0], "p10").as_f64().unwrap() < 0.95);
    assert_eq!((ev_field(m[0], "l_open"), ev_field(m[0], "l_last"), ev_field(m[0], "rounds")), (&2.into(), &2.into(), &8.into()));
    assert_eq!(c.tick.rounds, 8);
    assert_eq!(c.tick.matches, 1);
}

/// Round mode: each spiky round below 0.95 (with bursts) raises L by one at
/// the boundary after it, each calm round (>= 0.995, no burst) lowers it by
/// one at the next boundary. Both stations see the same complete, ordered
/// stream; the absent sets are exactly the raises and the inputs left out
/// are exactly one idle input per member per lowering.
#[test]
fn ladapt_round_steps_up_after_slow_rounds_and_down_after_calm_ones() {
    let mut r = rd_run(rd_cfg(LAdapt::Round), &RD_SCHEDULE, 900, 50);
    let c = r.net.relay.counters.clone();
    eprintln!("L open {} | ticks {:?} | {:?} | {:?}", r.l_open, r.ticks, c.tick, c.l_adapt);
    assert_eq!(r.l_open, 2);
    assert!(c.l_adapt.raises >= 2, "{:?}", c.l_adapt);
    assert!(c.l_adapt.lowers >= 2, "{:?}", c.l_adapt);
    let (absent, left) = rd_check_stream(&r);
    assert_eq!(absent.len() as u64, c.l_adapt.raises, "one absent set per raise: {:?}", absent);
    assert_eq!(left[0].len() as u64, c.l_adapt.lowers);
    assert_eq!(left[1].len() as u64, c.l_adapt.lowers);
    assert_eq!(c.l_adapt.dropped, 2 * c.l_adapt.lowers);
    let evs = r.net.relay.evlog.take().0;
    let ch: Vec<_> = evs.iter().filter(|e| e.ev == "l_change").collect();
    assert_eq!(ch.len() as u64, c.l_adapt.raises + c.l_adapt.lowers);
    // one step at a time, raises first (spiky), then lowerings (calm); every
    // change in its own round boundary
    let mut l = 2i64;
    let mut ups = true;
    for e in &ch {
        let (from, to) = (ev_field(e, "from").as_i64().unwrap(), ev_field(e, "to").as_i64().unwrap());
        assert_eq!(ev_field(e, "mode"), "round");
        assert_eq!(from, l);
        assert_eq!((to - from).abs(), 1, "one step");
        if to < from {
            ups = false;
        } else {
            assert!(ups, "no raise after the calm rounds began");
        }
        assert!((2..=9).contains(&to));
        l = to;
    }
    assert_eq!(r.net.relay.ds_state(1).map(|x| x.2), None, "closed");
    let m: Vec<_> = evs.iter().filter(|e| e.ev == "tick_match").collect();
    assert_eq!(ev_field(m[0], "l_last").as_i64().unwrap(), l);
    assert_eq!(ev_field(m[0], "raises").as_u64().unwrap(), c.l_adapt.raises);
    assert_eq!(ev_field(m[0], "lowers").as_u64().unwrap(), c.l_adapt.lowers);
    // the raises bought real time: the last spiky round ran faster than the first
    assert!(r.ticks[3].0 > r.ticks[0].0, "{:?}", r.ticks);
}

/// Round mode never changes L in the middle of a round: no change without a
/// pause of the game, however slow the link (one long spiky round).
#[test]
fn ladapt_round_waits_for_a_boundary() {
    let r = rd_run(rd_cfg(LAdapt::Round), &[true], 2400, 0);
    let c = &r.net.relay.counters;
    assert_eq!((c.l_adapt.raises, c.l_adapt.lowers, c.tick.rounds), (0, 0, 0), "{:?}", c.l_adapt);
    assert!(c.tick.ratio_min < 0.9, "{:?}", c.tick);
    rd_check_stream(&r);
}

/// Round mode stays within the policy: a fixed L is never changed, and a
/// raise never goes above the policy's max.
#[test]
fn ladapt_round_respects_fixed_l_and_the_ceiling() {
    let mut cfg = rd_cfg(LAdapt::Round);
    cfg.l_policy = LPolicy::Fixed(2);
    let r = rd_run(cfg, &[true, true, false], 900, 50);
    assert_eq!((r.net.relay.counters.l_adapt.raises, r.net.relay.counters.l_adapt.lowers), (0, 0));
    let mut cfg = rd_cfg(LAdapt::Round);
    cfg.l_policy = LPolicy::auto(3);
    let r = rd_run(cfg, &[true, true, true], 900, 50);
    let c = &r.net.relay.counters.l_adapt;
    assert_eq!(c.raises, 1, "2 -> 3, the policy's max: {:?}", c);
    assert_eq!(c.l_last, 3);
}

// --------------------------------------- U3I-7 ruling 53 (3): the first pick

/// The lobby's uplink: 3 ms, with a 45 ms bump for 2 frames every 50
/// frames (a Wi-Fi that is not calm). Returns (L of the first DS_OPEN, its
/// why, L of the second DS_OPEN of the same lobby room after 40 s of
/// match).
fn first_pick_scenario(first_step: u32, bumpy: bool) -> (u32, String, u32) {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(9);
    cfg.l_first_step = first_step;
    let mut net = Net::new(2, cfg);
    net.up_delay_us = 3_000;
    net.start_parent(1);
    for f in 0..(8_000 / 17) {
        net.up_delay_us = if bumpy && f % 50 < 2 { 45_000 } else { 3_000 };
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 3_000;
    ds_open(&mut net, 1, 1, 0x00FF);
    // the uplink queue may still hold a bump: let the DS_OPEN through
    net.run(200_000);
    let l1 = net.c(0).ds.clone().expect("parent ds").l;
    let why1 = net.relay.counters.auto_l_why.clone();
    for f in 0..(40_000 / 17) {
        net.up_delay_us = if bumpy && f % 50 < 2 { 45_000 } else { 3_000 };
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 3_000;
    ds_open(&mut net, 2, 1, 0x00FF);
    net.run(200_000);
    let l2 = net.c(0).ds.clone().expect("parent ds").l;
    assert_eq!(net.c(0).ds.clone().unwrap().epoch, 2);
    eprintln!("first_step {} bumpy {}: L1 {} L2 {} ({})", first_step, bumpy, l1, l2, net.relay.counters.auto_l_why);
    (l1, why1, l2)
}

/// The first game of a lobby room takes one step more than its rule when
/// the rule asks for more than the native L (its few seconds of history
/// under-estimate the tail); a calm LAN stays at 2; the second game keeps
/// the session rule; the ceiling stays 9.
#[test]
fn first_pick_is_one_step_safer_except_on_a_calm_lan() {
    let (l1, why, l2) = first_pick_scenario(1, false);
    assert_eq!((l1, l2), (2, 2), "calm LAN: native L ({})", why);
    assert!(!why.contains("first game"), "{}", why);
    let (b1, _, b2) = first_pick_scenario(0, true);
    let (s1, why, s2) = first_pick_scenario(1, true);
    eprintln!("bumpy: without the step {} / {}, with it {} / {} ({})", b1, b2, s1, s2, why);
    assert!(b1 > 2 && b1 < 9, "the rule asks for more than native: {}", b1);
    assert_eq!(s1, b1 + 1, "{}", why);
    assert!(why.starts_with("first game +1"), "{}", why);
    assert_eq!(s2, b2, "the second game keeps the session rule");
    // never above the policy's max
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(4);
    let mut net = Net::new(2, cfg);
    net.start_parent(1);
    for f in 0..(8_000 / 17) {
        net.up_delay_us = if f % 50 < 2 { 45_000 } else { 3_000 };
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 3_000;
    ds_open(&mut net, 1, 1, 0x00FF);
    net.run(200_000);
    let l = net.c(0).ds.clone().unwrap().l;
    assert_eq!(l, 4, "{}", net.relay.counters.auto_l_why);
}

/// N-GECIKME: the first DS_OPEN of a late-fill relay (`late`) after an 8-s lobby whose uplink takes `delay(frame)` us.
/// Returns (L, why).
fn first_late(late: bool, steady_ms: Option<f64>, max: u32, n: usize, delay: impl Fn(usize, usize) -> u64) -> (u32, String) {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(max);
    cfg.late_fill = late;
    cfg.stats_push_us = 16_000;
    if let Some(ms) = steady_ms {
        cfg.l_first_steady_ms = ms;
    }
    let mut net = Net::new(n, cfg);
    net.start_parent(1);
    for f in 0..(8_000 / 17) {
        for i in 0..n {
            net.up_delay_us = delay(f, i);
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = 0;
    ds_open(&mut net, 1, 1, 0x00FF);
    net.run(200_000);
    (net.c(0).ds.clone().expect("parent ds").l, net.relay.counters.auto_l_why.clone())
}

/// N-GECIKME: with late fill the first game of a steady lobby room takes the rule's own L; an uneven link, a relay without
/// late fill and `--l-first-steady-ms 0` keep the step; a calm LAN stays at the native L in every case.
#[test]
fn first_game_of_a_steady_room_takes_no_step() {
    let steady = |f: usize, _: usize| 28_000 + (f % 3) as u64 * 1_000;
    let uneven = |f: usize, _: usize| if f % 9 == 0 { 42_000 } else { 28_000 };
    let (l, why) = first_late(true, None, 9, 2, steady);
    assert_eq!(l, 3, "{}", why);
    assert!(why.starts_with("first game, steady links: L=3"), "{}", why);
    for (late, ms) in [(false, None), (true, Some(0.0))] {
        let (l, why) = first_late(late, ms, 9, 2, steady);
        assert_eq!(l, 4, "{}", why);
        assert!(why.starts_with("first game +1"), "{}", why);
    }
    let (l, why) = first_late(true, None, 9, 2, uneven);
    assert!(why.starts_with("first game +1") && l > 4, "{} {}", l, why);
    let (l, why) = first_late(true, None, 9, 3, |_, _| 3_000);
    assert!(l == 2 && !why.contains("first game"), "{} {}", l, why);
    // the ceiling holds: nothing to add there
    let (l, why) = first_late(true, None, 3, 2, uneven);
    assert!(l == 3 && !why.contains("first game"), "{} {}", l, why);
}

// ------------------------- v3.1 L9: one Wi-Fi spike in the first game's lobby

/// A first-pick room (2 stations): a lobby of `lobby_frames` frames on a
/// jittery uplink (`base_us` plus 0..9 ms by frame), held at `spike_us` for
/// 4 frames from every frame in `spikes` (hold and release: the uplink is in
/// order); the first DS_OPEN; `match_frames` frames of match on the jittery
/// uplink without spikes; the second DS_OPEN. Returns (L1, why1, L2, why2).
fn spike_pick_m(
    filter: bool,
    max: u32,
    base_us: u64,
    spike_us: u64,
    spikes: &[usize],
    lobby_frames: usize,
    match_frames: usize,
) -> (u32, String, u32, String) {
    let mut cfg = Net::cfg();
    cfg.l_policy = LPolicy::auto(max);
    cfg.l_spike_filter = filter;
    // the relay sends every station something every frame (as the in-game
    // lobby's MP traffic does), so each datagram carries a fresh echo and
    // a held uplink shows in the RTT samples
    cfg.stats_push_us = 16_000;
    let mut net = Net::new(2, cfg);
    let delay = |f: usize| -> u64 {
        if spikes.iter().any(|s| f >= *s && f < s + 4) {
            spike_us
        } else {
            base_us + ((f * 7) % 10) as u64 * 1000
        }
    };
    net.up_delay_us = base_us;
    net.start_parent(1);
    for f in 0..lobby_frames {
        net.up_delay_us = delay(f);
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = base_us;
    ds_open(&mut net, 1, 1, 0x00FF);
    net.run(200_000);
    let l1 = net.c(0).ds.clone().expect("parent ds").l;
    let why1 = net.relay.counters.auto_l_why.clone();
    for f in 0..match_frames {
        net.up_delay_us = base_us + ((f * 7) % 10) as u64 * 1000;
        for i in 0..2 {
            net.c(i).frame();
        }
        net.run(17_000);
    }
    net.up_delay_us = base_us;
    ds_open(&mut net, 2, 1, 0x00FF);
    net.run(200_000);
    let l2 = net.c(0).ds.clone().expect("parent ds").l;
    let why2 = net.relay.counters.auto_l_why.clone();
    eprintln!("L9 filter {} max {} spikes {:?}: L1 {} L2 {}\n  why1: {}\n  why2: {}", filter, max, spikes, l1, l2, why1, why2);
    (l1, why1, l2, why2)
}

/// [`spike_pick_m`] with 40 s of match.
fn spike_pick(filter: bool, max: u32, base_us: u64, spike_us: u64, spikes: &[usize], lobby_frames: usize) -> (u32, String, u32, String) {
    spike_pick_m(filter, max, base_us, spike_us, spikes, lobby_frames, 40_000 / 17)
}

/// L9 (AIR30-L9, 4 Nov: a 23-ms player got 150 ms): one 84-ms hold in the
/// first game's 10-s lobby took the 3.0 rule to the ceiling (session p99.5
/// = the spike, x2); with the spike filter the first game gets what the same
/// lobby without the spike gets, at the 150-ms and at the default 83-ms
/// ceiling. The second game is the same with or without the filter.
#[test]
fn l9_first_pick_leaves_one_spike_out() {
    let lobby = 10_000 / 17;
    for max in [9u32, 5] {
        let (calm, why_calm, calm2, _) = spike_pick(true, max, 20_000, 84_000, &[], lobby);
        let (old, why_old, old2, _) = spike_pick(false, max, 20_000, 84_000, &[300], lobby);
        let (new, why_new, new2, _) = spike_pick(true, max, 20_000, 84_000, &[300], lobby);
        assert_eq!(old, max, "3.0 rule: one spike takes the first game to the ceiling ({})", why_old);
        assert_eq!(new, calm, "the spike filter: as without the spike ({} | {})", why_new, why_calm);
        assert!(new < old, "{}", why_new);
        assert!(why_new.starts_with("isolated spikes left out (slot"), "{}", why_new);
        // the event log's ds_open.why (cut to WHY_MAX) still says so, and names the first slot
        let cut = blt2_net::evlog::cut_chars(&why_new, blt2_net::evlog::WHY_MAX);
        assert!(cut.starts_with("isolated spikes left out (slot0 p99.5 85 -> "), "{}", cut);
        assert!(!why_old.contains("isolated spikes"), "{}", why_old);
        assert!(!why_calm.contains("isolated spikes"), "nothing to leave out without a spike: {}", why_calm);
        assert_eq!(new2, old2, "the second game does not depend on the filter");
        assert_eq!(new2, calm2, "and is the calm room's");
    }
}

/// L9: the filter holds while the session history is short, not only in the
/// first game: after a 3-s first match the rematch's 13 s of history still
/// carry the lobby's spike in their p99.5 (the 3.0 rule: the ceiling again).
#[test]
fn l9_short_rematch_leaves_the_spike_out_too() {
    let lobby = 10_000 / 17;
    let (_, _, old2, why_old2) = spike_pick_m(false, 9, 20_000, 84_000, &[300], lobby, 3_000 / 17);
    let (_, _, new2, why_new2) = spike_pick_m(true, 9, 20_000, 84_000, &[300], lobby, 3_000 / 17);
    let (_, _, calm2, _) = spike_pick_m(true, 9, 20_000, 84_000, &[], lobby, 3_000 / 17);
    assert_eq!(old2, 9, "{}", why_old2);
    assert_eq!(new2, calm2, "{} ", why_new2);
    assert!(why_new2.contains("match 2 of this lobby room") && why_new2.contains("isolated spikes left out"), "{}", why_new2);
}

/// L9: a spike that two seconds of the lobby saw, a link that holds every
/// second, and a link that is slow all the time keep the 3.0 choice (the
/// filter only takes one second out).
#[test]
fn l9_first_pick_keeps_repeated_spikes_and_slow_links() {
    let lobby = 10_000 / 17;
    let every: Vec<usize> = (0..lobby).step_by(59).collect();
    for spikes in [vec![120usize, 420], every] {
        let (old, why_old, _, _) = spike_pick(false, 9, 20_000, 84_000, &spikes, lobby);
        let (new, why_new, _, _) = spike_pick(true, 9, 20_000, 84_000, &spikes, lobby);
        assert_eq!(new, old, "{} | {}", why_new, why_old);
        assert!(new >= 6, "a spiky link still gets a high L: {}", why_new);
        assert!(!why_new.contains("isolated spikes"), "{}", why_new);
    }
    // always slow (90 ms, no spike): high either way
    let (old, _, _, _) = spike_pick(false, 9, 90_000, 0, &[], lobby);
    let (new, why_new, _, _) = spike_pick(true, 9, 90_000, 0, &[], lobby);
    assert_eq!(new, old);
    assert!(new >= 7, "{}", why_new);
}

/// The measurement is observation only: with `tick_log` on or off (mode
/// off) the stations consume the same sets at the same frames, and every
/// relay counter but the measurement's own is the same.
#[test]
fn tick_log_is_observation_only() {
    let run = |tick_log: bool| {
        let mut cfg = rd_cfg(LAdapt::Off);
        cfg.tick_log = tick_log;
        rd_run(cfg, &[true, false, true], 700, 40)
    };
    let (a, b) = (run(true), run(false));
    assert_eq!(a.ticks, b.ticks);
    assert_eq!(a.sets.len(), b.sets.len());
    for st in 0..2 {
        assert_eq!(a.sets[st].len(), b.sets[st].len());
        for (x, y) in a.sets[st].iter().zip(b.sets[st].iter()) {
            assert_eq!((x.n, x.recv_bitmap, &x.data), (y.n, y.recv_bitmap, &y.data));
        }
    }
    let strip = |r: &RdRun| {
        let mut c = r.net.relay.counters.clone();
        c.tick = Default::default();
        c.l_adapt = Default::default();
        c.auto_l_ms_last = 0.0;
        serde_json::to_string(&c).unwrap()
    };
    assert_eq!(strip(&a), strip(&b));
    let (la, lb) = (a.net.relay.counters.tick.logged, b.net.relay.counters.tick.logged);
    assert!(la >= 3 && lb == 0, "windows logged: on {} off {}", la, lb);
}

// ------------------------------------------------- V3-HOSTMIG F2 host statue

/// `n` stations, K1 and hostmig on (min live 2), the K1-test timings
/// (t_drop 1 s, K1/host drop 0.7 s), beacons pushed every 100 ms; the
/// parent sends a beacon and rounds 100.. before the match.
fn hm_net(n: usize, f: impl FnOnce(&mut RelayConfig)) -> (Net, Vec<u8>, Vec<u32>) {
    let mut cfg = Net::cfg();
    cfg.k1_statue = true;
    cfg.host_statue = true;
    cfg.host_statue_min_live = 2;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    cfg.beacon_push_us = 100_000;
    f(&mut cfg);
    let mut net = Net::new(n, cfg);
    net.start_parent(1);
    let b = Beacon { bss_epoch: 1, version: 1, flags: 3, pparam: vec![0x11; 16], ginfo: vec![0x22; 8] };
    net.c(0).send_u(&Record::Beacon(b));
    net.run(5_000);
    let mut used = vec![];
    let kids: Vec<usize> = (1..n).collect();
    let ids = associate(&mut net, &kids, 1, &mut used);
    let bitmap = ((1u32 << n) - 1) as u16;
    ds_open(&mut net, 1, 1, bitmap);
    for r in 100..103u32 {
        parent_round(&mut net, 1, r);
        net.run(2_000);
    }
    let mut aids = vec![0u8];
    aids.extend(ids.iter().map(|x| x.0));
    let aes: Vec<u32> = std::iter::once(0).chain(ids.iter().map(|x| x.1)).collect();
    for i in 0..n {
        let _ = net.take(i);
    }
    (net, aids, aes)
}

/// The k1_rec of station `aid` with flag2 = the member set | 1 on the parent.
fn hm_frame(net: &mut Net, live: &[usize], aids: &[u8], flag2: u8, sets: &mut Vec<(usize, DsSet)>) {
    for (k, &i) in live.iter().enumerate() {
        if let Some(set) = net.c(i).ds_take_set() {
            sets.push((i, set));
            if let Some(ds) = net.c(i).ds.as_ref() {
                let n = ds.next_input();
                let mut rec = k1_rec(aids[k], n);
                if aids[k] == 0 {
                    rec[0x0B] = flag2;
                }
                net.c(i).ds_push_input(rec);
            }
        }
        net.c(i).frame();
    }
    net.run(17_000);
}

fn rounds_got(net: &mut Net, i: usize) -> (Vec<WmRound>, Vec<Record>) {
    let r = net.r_records(i);
    (rounds_of(r.clone()), r)
}

/// HM: a parent silent in a running match becomes a host statue: no LOST,
/// no DS_CLOSE, no DISASSOC; the first synthetic round leaves in the same
/// poll as the decision and then one per FRAME_US, numbered on from the
/// parent's last round with each child's epochs and no packets; the
/// cached beacon keeps going through the stall and under the statue; aid
/// 0's record is the recipe of the lead's record of the same set.
#[test]
fn hm_silent_parent_becomes_host_statue() {
    let (mut net, aids, aes) = hm_net(3, |_| {});
    let mut sets = Vec::new();
    for _ in 0..20 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
    }
    for i in 0..3 {
        let _ = net.take(i);
    }
    let _ = net.relay.take_events();
    net.blocked[0] = true;
    // step 1 ms at a time to the decision
    let mut steps = 0;
    while net.relay.counters.hostmig.statues == 0 {
        net.c(1).frame();
        net.c(2).frame();
        net.run(1_000);
        steps += 1;
        assert!(steps < 2_000, "no statue");
    }
    assert_eq!(net.relay.counters.hostmig.phantom_rounds, 1, "first synthetic round in the same poll");
    assert_eq!(net.relay.counters.hostmig.phantom_round_copies, 2);
    assert!(net.relay.counters.hostmig.beacons_kept >= 2, "beacon kept during the stall");
    let ev = net.relay.take_events();
    assert!(ev.contains(&RelayEvent::HostStatue { room: 1, slot: 0 }), "{:?}", ev);
    assert!(!ev.iter().any(|e| matches!(e, RelayEvent::ParentLost { .. } | RelayEvent::RoomEmpty(_))));
    for _ in 0..60 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07, &mut sets);
    }
    for k in [1usize, 2] {
        let (rounds, recs) = rounds_got(&mut net, k);
        assert!(!recs.iter().any(|r| matches!(r, Record::Disassoc(_) | Record::DsClose(_))), "{:?}", recs);
        assert!(!recs.iter().any(|r| matches!(r, Record::ParentState(_))), "no PARENT_STATE (LOST)");
        // 1.02 s + the decision step at 16.715 ms per round
        assert!((58..=66).contains(&rounds.len()), "rounds {}", rounds.len());
        assert_eq!(rounds[0].round, 103, "continues the parent's 100..102");
        for w in rounds.windows(2) {
            assert_eq!(w[1].round, w[0].round + 1);
        }
        assert!(rounds.iter().all(|r| r.bss_epoch == 1 && r.assoc_epoch == aes[k] && r.pkts.is_empty() && r.flags == 0));
        let beacons = net.take(k).len();
        let _ = beacons;
    }
    assert_eq!(net.relay.counters.violations, 0);
    assert_eq!(net.relay.counters.ds_halted, 0);
    assert_eq!(net.relay.counters.epoch_resets, 0);
    // sets: aid 0 = host_statue_record(lead's record of the same set)
    let mut statue = 0;
    let mut released = 0;
    for (_, set) in sets.iter().filter(|(i, _)| *i == 1) {
        assert_eq!(set.recv_bitmap, if set.n < 3 { 0 } else { 0x07 }, "set {}", set.n);
        if set.n < 3 {
            continue;
        }
        let a0 = set.slot(0).unwrap();
        if a0[8] == 1 {
            continue; // the parent's own record (keys aid + 1)
        }
        statue += 1;
        let lead = set.slot(aids[1]).unwrap();
        let rel = a0[0x0A] & 1 != 0;
        released += rel as u32;
        assert_eq!(a0, blt2_net::dsseq::host_statue_record(lead, rel, 0x07).as_slice(), "set {}", set.n);
    }
    assert!(statue > 40, "statue records {}", statue);
    assert_eq!(released, blt2_net::dsseq::K1_RELEASE_RECORDS);
    let snap = net.relay.snapshot();
    let hs = snap.per_room[0].host_statue.clone().expect("snapshot");
    assert_eq!((hs.slot, hs.flag2, hs.lead, hs.why.as_str()), (0, 0x07, Some(aids[1]), "timeout"));
    assert!(snap.per_room[0].hostmig);
    assert_eq!(snap.counters.hostmig.flag2_mismatch, 0);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i2_asserts + snap.counters.i3_asserts, 0);
    // children's beacons arrived during the stall and under the statue
    assert!(net.relay.counters.hostmig.beacons_kept >= 8, "{:?}", net.relay.counters.hostmig);
}

/// v3 port of R-1d (hotfix 26d4e42) with V3-HOSTMIG F2: the global R-lane
/// bound (`r_held_max`) drops the session holding the most with QUEUE_CAP,
/// and in a hostmig room a parent dropped this way in a running match
/// becomes a host statue like any other QUEUE_CAP drop: the match goes on
/// for the children (no LOST, no DS halt), counted once in
/// `mem.r_held_drops` and `r_cap_violations`. Here the parent's downlink is
/// dead while its uplink lives (it keeps sending rounds, the children
/// answer), so its R lane grows past a small bound; the children's stay
/// near empty and are not touched.
#[test]
fn hm_parent_dropped_by_the_r_held_bound_becomes_a_host_statue() {
    let (mut net, aids, aes) = hm_net(3, |c| c.r_held_max = 16 << 10);
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
    }
    assert!(net.relay.snapshot().counters.mem.is_zero());
    let _ = net.relay.take_events();
    net.down_blocked[0] = true;
    let mut round = 200u32;
    while net.relay.counters.hostmig.statues == 0 {
        parent_round(&mut net, 1, round);
        net.run(1_000);
        for k in 1..3usize {
            let pkts = vec![WmPacket { dest: 1, port: 15, prio: 0, data: vec![0x5A; 48] }];
            let rep = WmReply { bss_epoch: 1, assoc_epoch: aes[k], round, aid: aids[k], pkts };
            assert!(net.c(k).send_r(&Record::WmReply(rep), false));
        }
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
        round += 1;
        assert!(round < 400, "no statue: mem {:?} hostmig {:?}", net.relay.counters.mem, net.relay.counters.hostmig);
    }
    assert!(round > 205, "the bound acted only once the parent's lane had grown (round {})", round);
    let c = net.relay.counters.clone();
    assert_eq!((c.mem.r_held_drops, c.mem.hist_refused), (1, 0), "{:?}", c.mem);
    assert_eq!((c.r_cap_violations, c.sessions_violation), (1, 1));
    assert_eq!((c.hostmig.statues, c.hostmig.refused, c.hostmig.parent_lost), (1, 0, 0));
    let ev = net.relay.take_events();
    assert!(ev.contains(&RelayEvent::HostStatue { room: 1, slot: 0 }), "{:?}", ev);
    let hs = net.relay.snapshot().per_room[0].host_statue.clone().expect("statue");
    assert_eq!((hs.slot, hs.why.as_str()), (0, "queue_cap"));
    // the match goes on for the children under the statue
    for k in 1..3usize {
        let _ = net.take(k);
    }
    for _ in 0..30 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07, &mut sets);
    }
    for k in 1..3usize {
        let (rounds, recs) = rounds_got(&mut net, k);
        assert!(rounds.len() >= 25, "synthetic rounds {}", rounds.len());
        assert!(
            !recs.iter().any(|r| matches!(r, Record::Disassoc(_) | Record::DsClose(_) | Record::ParentState(_))),
            "{:?}",
            recs
        );
    }
    let c = net.relay.counters.clone();
    assert_eq!((c.ds_halted, c.violations, c.mem.r_held_drops), (0, 0, 1));
    assert_eq!(net.relay.snapshot().sessions, 2);
}

/// HM-E4 / plan finding 1: a RESET with DataSharing open (the in-game
/// Quit) stays native: DS_CLOSE FINAL, DISASSOC, no statue.
#[test]
fn hm_reset_with_ds_open_stays_native() {
    let (mut net, aids, _) = hm_net(3, |_| {});
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
    }
    let _ = net.take(1);
    parent_reset(&mut net, 1);
    net.run(20_000);
    let r1 = net.r_records(1);
    assert!(r1.iter().any(|r| matches!(r, Record::DsClose(d) if d.reason == ds_close_reason::RESET)), "{:?}", r1);
    assert!(r1.iter().any(|r| matches!(r, Record::Disassoc(_))));
    assert!(r1.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::RESET)));
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    assert_eq!(net.relay.counters.hostmig.ended_ds_open, 0);
    // an ENDED after the RESET is native too (no RESET-less ENDED)
    let end = ParentState { bss_epoch: 1, state: parent_state::ENDED, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(end), true);
    net.run(20_000);
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    assert!(!net.relay.take_events().iter().any(|e| matches!(e, RelayEvent::HostStatue { .. } | RelayEvent::ParentLost { .. })));
}

/// Plan finding 1: an ENDED that arrives with DataSharing still open (no
/// RESET before it: an app teardown) is the parent's drop: a host statue,
/// the ENDED is not forwarded and nobody is deauthenticated.
#[test]
fn hm_ended_with_ds_open_becomes_statue() {
    let (mut net, aids, aes) = hm_net(3, |_| {});
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
    }
    let _ = net.take(1);
    let end = ParentState { bss_epoch: 1, state: parent_state::ENDED, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(end.clone()), true);
    net.run(3_000);
    assert_eq!(net.relay.counters.hostmig.ended_ds_open, 1);
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    assert_eq!(net.relay.snapshot().per_room[0].host_statue.as_ref().map(|h| h.why.clone()), Some("left".to_string()));
    net.blocked[0] = true;
    for _ in 0..30 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07, &mut sets);
    }
    let (rounds, r1) = rounds_got(&mut net, 1);
    assert!(!r1.iter().any(|r| matches!(r, Record::ParentState(_) | Record::Disassoc(_) | Record::DsClose(_))), "{:?}", r1);
    assert!(rounds.len() >= 25 && rounds.iter().all(|r| r.assoc_epoch == aes[1]));
    assert_eq!(net.relay.counters.ds_halted, 0);
    // the same ENDED in a 2-station room (statue refused) stays native
    let (mut net, aids, _) = hm_net(2, |_| {});
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03, &mut sets);
    }
    let _ = net.take(1);
    net.c(0).send_r(&Record::ParentState(end), true);
    net.run(20_000);
    let r1 = net.r_records(1);
    assert!(r1.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::ENDED)));
    assert!(r1.iter().any(|r| matches!(r, Record::Disassoc(_))));
    assert_eq!(net.relay.counters.hostmig.statues, 0);
}

/// HM: the parent lost before DataSharing opens (the game's lobby) takes
/// today's path at T_drop (PARENT_STATE LOST); the lobby hears ParentLost.
#[test]
fn hm_parent_lost_before_datasharing_is_native() {
    let mut cfg = Net::cfg();
    cfg.host_statue = true;
    cfg.k1_statue = true;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    let mut net = Net::new(3, cfg);
    net.start_parent(1);
    let mut used = vec![];
    associate(&mut net, &[1, 2], 1, &mut used);
    let _ = net.take(1);
    let _ = net.relay.take_events();
    net.blocked[0] = true;
    for _ in 0..70 {
        net.c(1).frame();
        net.c(2).frame();
        net.run(17_000);
    }
    let r1 = net.r_records(1);
    assert!(r1.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::LOST)));
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    assert_eq!(net.relay.counters.hostmig.refused, 1);
    assert_eq!(net.relay.counters.sessions_timeout, 1);
    let ev = net.relay.take_events();
    assert!(ev.contains(&RelayEvent::ParentLost { room: 1, slot: 0 }), "{:?}", ev);
}

/// HM: a child's DISASSOC under a host statue makes a K1 statue (no parent:
/// no ghost reply, no RESUMED) and the lead moves to the next live aid;
/// the last live child cannot be a statue: the native halt, then the host
/// statue ends as a parent loss (LOST, ParentLost); its session's BYE
/// empties the room.
#[test]
fn hm_child_statue_under_host_statue_then_the_end() {
    let (mut net, aids, aes) = hm_net(4, |_| {});
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2, 3], &aids, 0x0F, &mut sets);
    }
    net.blocked[0] = true;
    for _ in 0..50 {
        hm_frame(&mut net, &[1, 2, 3], &aids[1..], 0x0F, &mut sets);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    let lead0 = net.relay.snapshot().per_room[0].ds_stats.clone().unwrap();
    assert_eq!(lead0.host_lead_changes, 0);
    // the lead (slot 1) quits
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[1], aid: aids[1], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    net.run(3_000);
    assert_eq!(net.relay.counters.k1_statues, 1);
    assert_eq!(net.relay.counters.k1_ghost_replies, 0);
    sets.clear();
    for _ in 0..30 {
        hm_frame(&mut net, &[2, 3], &aids[2..], 0x0F, &mut sets);
    }
    let st = net.relay.snapshot().per_room[0].ds_stats.clone().unwrap();
    assert_eq!(st.host_lead_changes, 1);
    for (_, set) in sets.iter().filter(|(i, _)| *i == 2).skip(5) {
        let lead = set.slot(aids[2]).unwrap();
        let a0 = set.slot(0).unwrap();
        let a1 = set.slot(aids[1]).unwrap();
        assert_eq!(a0, blt2_net::dsseq::host_statue_record(lead, a0[0x0A] & 1 != 0, 0x0F).as_slice(), "set {}", set.n);
        assert_eq!(a1, blt2_net::dsseq::k1_statue_record(lead, a1[0x0A] & 1 != 0).as_slice(), "set {}", set.n);
    }
    // slot 2 quits: a statue; slot 3 is the last live child
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[2], aid: aids[2], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(2).send_r(&Record::Disassoc(dis), true);
    for _ in 0..10 {
        hm_frame(&mut net, &[3], &aids[3..], 0x0F, &mut sets);
    }
    assert_eq!(net.relay.counters.k1_statues, 2);
    let _ = net.relay.take_events();
    let _ = net.take(3);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: aes[3], aid: aids[3], origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(3).send_r(&Record::Disassoc(dis), true);
    net.run(10_000);
    assert_eq!(net.relay.counters.k1_fallback_native, 1);
    assert_eq!(net.relay.counters.ds_halted, 1);
    assert_eq!(net.relay.counters.hostmig.ended, 1);
    assert!(net.relay.snapshot().per_room[0].host_statue.is_none());
    let ev = net.relay.take_events();
    assert!(ev.contains(&RelayEvent::ParentLost { room: 1, slot: 0 }), "{:?}", ev);
    let r3 = net.r_records(3);
    assert!(r3.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::LOST)), "{:?}", r3);
    // room empty: the remaining sessions leave
    for i in 1..4 {
        net.c(i).send_u(&Record::Bye(Bye { reason: 0 }));
    }
    net.run(10_000);
    assert!(net.relay.take_events().contains(&RelayEvent::RoomEmpty(1)));
    assert_eq!(net.relay.session_count(), 0);
}

/// HM: the old host's runner comes back on its ticket after the statue:
/// REJECT ROOM_CLOSED, it never rebinds into the statue's seat; an
/// ASSOC_REQ under the statue is refused at once.
#[test]
fn hm_hello_on_the_retired_parent_ticket_is_rejected() {
    let (mut net, aids, _) = hm_net(3, |_| {});
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1, 2], &aids, 0x07, &mut sets);
    }
    net.blocked[0] = true;
    for _ in 0..50 {
        hm_frame(&mut net, &[1, 2], &aids[1..], 0x07, &mut sets);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    let created = net.relay.counters.sessions_created;
    net.blocked[0] = false;
    net.clients[0] = Some(client(0, 0x9000, 500));
    net.addrs[0] = addr(0, 5);
    net.run(30_000);
    assert!(!net.c(0).is_established());
    let ev = net.take(0);
    assert!(ev.iter().any(|e| matches!(e, ClientEvent::Rejected(r) if *r == reject_reason::ROOM_CLOSED)), "{:?}", ev);
    assert!(net.relay.counters.hostmig.hello_retired >= 1);
    assert_eq!(net.relay.counters.sessions_created, created);
    assert!(net.relay.snapshot().per_room[0].host_statue.is_some());
    // a (re)association under the statue: refused, not held
    let _ = net.take(1);
    net.assoc_req(1, 1, 77);
    net.run(5_000);
    let r1 = net.r_records(1);
    assert!(r1.iter().any(|r| matches!(r, Record::AssocResp(a) if a.result == assoc_result::REFUSED)), "{:?}", r1);
    assert_eq!(net.relay.counters.hostmig.assoc_refused, 1);
}

/// HM-E5: min live 2 refuses the statue in a 2-station room: no early drop
/// at 0.7 s, no beacon kept, the native path at T_drop (LOST).
#[test]
fn hm_min_live_two_refuses_in_a_two_station_room() {
    let (mut net, aids, _) = hm_net(2, |_| {});
    let mut sets = Vec::new();
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03, &mut sets);
    }
    let _ = net.take(1);
    let _ = net.relay.take_events();
    net.blocked[0] = true;
    for i in 0..70 {
        hm_frame(&mut net, &[1], &aids[1..], 0x03, &mut sets);
        if i == 50 {
            // 0.85 s: past the 0.7 s host drop, before T_drop
            assert_eq!(net.relay.counters.sessions_timeout, 0);
        }
    }
    assert_eq!(net.relay.counters.hostmig.statues, 0);
    assert_eq!(net.relay.counters.hostmig.refused, 1);
    assert_eq!(net.relay.counters.hostmig.beacons_kept, 0);
    assert_eq!(net.relay.counters.ds_halted, 1);
    let r1 = net.r_records(1);
    assert!(r1.iter().any(|r| matches!(r, Record::ParentState(p) if p.state == parent_state::LOST)));
    assert!(net.relay.take_events().contains(&RelayEvent::ParentLost { room: 1, slot: 0 }));
    // with min live 1 the lone child plays on
    let (mut net, aids, _) = hm_net(2, |c| c.host_statue_min_live = 1);
    for _ in 0..10 {
        hm_frame(&mut net, &[0, 1], &aids, 0x03, &mut sets);
    }
    net.blocked[0] = true;
    for _ in 0..70 {
        hm_frame(&mut net, &[1], &aids[1..], 0x03, &mut sets);
    }
    assert_eq!(net.relay.counters.hostmig.statues, 1);
    assert_eq!(net.relay.counters.ds_halted, 0);
}

/// Flag off, or a room opened without hostmig: every datagram the relay
/// sends (time, destination, bytes) and every counter are the same as with
/// the flag off; rooms are byte-identical to before stage 2.
fn hm_transcript(host_statue: bool, room_hostmig: bool) -> (u64, u64, String, Vec<String>) {
    let mut cfg = Net::cfg();
    cfg.k1_statue = true;
    cfg.host_statue = host_statue;
    cfg.t_drop_us = 1_000_000;
    cfg.k1_drop_us = 700_000;
    let mut relay = Relay::new_seeded(cfg, 9);
    let members: Vec<(Ticket, u8, u8)> =
        (0..3u8).map(|s| (Ticket::dev(SECRET, "SCN", s), s, if s == 0 { 0 } else { 1 })).collect();
    relay.open_room_hostmig(1, "SCN", &members, 600_000_000, true, room_hostmig);
    let mut net = Net {
        relay,
        clients: (0..3u8).map(|s| Some(client(s, 0x100 + s as u64, 10))).collect(),
        addrs: (0..3).map(|i| addr(i, 0)).collect(),
        now: 1_000,
        events: vec![Vec::new(); 3],
        blocked: vec![false; 3],
        down_blocked: vec![false; 3],
        up_delay_us: 0,
        uplink: std::collections::VecDeque::new(),
    };
    let mut h = (0xcbf2_9ce4_8422_2325u64, 0u64);
    let step = |net: &mut Net, us: u64, h: &mut (u64, u64)| {
        let end = net.now + us;
        while net.now < end {
            let now = net.now;
            for i in 0..3 {
                let blocked = net.blocked[i];
                if let Some(c) = net.clients[i].as_mut() {
                    for d in c.poll(now) {
                        if !blocked {
                            net.relay.on_datagram(now, net.addrs[i], &d);
                        }
                    }
                }
            }
            net.relay.poll(now);
            net.relay.flush(now);
            let mut out: Vec<(String, Vec<u8>)> = net.relay.take_out().into_iter().map(|o| (o.dst.to_string(), o.bytes)).collect();
            out.sort();
            for (d, b) in out {
                for x in now.to_le_bytes().iter().chain(d.as_bytes()).chain(b.iter()) {
                    h.0 ^= *x as u64;
                    h.0 = h.0.wrapping_mul(0x100_0000_01b3);
                }
                h.1 += 1;
                if let Some(i) = net.addrs.iter().position(|a| a.to_string() == d) {
                    if !net.blocked[i] {
                        if let Some(c) = net.clients[i].as_mut() {
                            c.on_datagram(now, &b);
                            net.events[i].extend(c.take_events());
                        }
                    }
                }
            }
            net.now += 1_000;
        }
    };
    step(&mut net, 50_000, &mut h);
    let st = ParentState { bss_epoch: 1, state: parent_state::STARTED, entry_open: true, max_entry: 7, parent_max: 512, child_max: 48, mac: [0; 6] };
    net.c(0).send_r(&Record::ParentState(st), true);
    step(&mut net, 5_000, &mut h);
    for k in 1..3 {
        net.assoc_req(k, 1, 1);
    }
    step(&mut net, 5_000, &mut h);
    let reqs: Vec<AssocReq> = net.r_records(0).into_iter().filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None }).collect();
    for (n, a) in reqs.iter().enumerate() {
        let resp = AssocResp { bss_epoch: 1, assoc_epoch: a.assoc_epoch, req_id: a.req_id, child_slot: a.child_slot, result: assoc_result::OK, aid: n as u8 + 1, parent_max: 512, child_max: 48 };
        net.c(0).send_r(&Record::AssocResp(resp), true);
    }
    step(&mut net, 5_000, &mut h);
    let d = DsOpen { ds_epoch: 1, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
    net.c(0).send_r(&Record::DsOpen(d), true);
    step(&mut net, 10_000, &mut h);
    let play = |net: &mut Net, live: &[usize], frames: usize, h: &mut (u64, u64)| {
        for _ in 0..frames {
            for &i in live {
                if net.c(i).ds_take_set().is_some() {
                    let n = net.c(i).ds.as_ref().unwrap().next_input();
                    let r = k1_rec(i as u8, n);
                    net.c(i).ds_push_input(r);
                }
                net.c(i).frame();
            }
            step(net, 17_000, h);
        }
    };
    play(&mut net, &[0, 1, 2], 20, &mut h);
    parent_round(&mut net, 1, 50);
    play(&mut net, &[0, 1, 2], 5, &mut h);
    // the host goes silent in the match, then a child quits
    net.blocked[0] = true;
    play(&mut net, &[1, 2], 80, &mut h);
    let dis = Disassoc { bss_epoch: 1, assoc_epoch: 1, aid: 1, origin: disassoc_origin::CHILD, reason: 0, child_slot: NO_SLOT };
    net.c(1).send_r(&Record::Disassoc(dis), true);
    play(&mut net, &[2], 20, &mut h);
    let mut c = net.relay.counters.clone();
    c.auto_l_ms_last = 0.0;
    // the session map iterates in a per-instance order: events as a set
    let mut evs: Vec<String> = net.relay.take_events().iter().map(|e| format!("{:?}", e)).collect();
    evs.sort();
    (h.0, h.1, serde_json::to_string(&c).unwrap(), evs)
}

#[test]
fn hm_flag_off_and_rooms_without_hostmig_are_byte_identical() {
    let off = hm_transcript(false, false);
    // the native path: the host's loss halts the match at T_drop
    assert!(off.1 > 100 && off.2.contains("\"ds_halted\":1"), "datagrams {} {}", off.1, off.2);
    assert_eq!(hm_transcript(false, true), off, "flag off, room asked for it");
    assert_eq!(hm_transcript(true, false), off, "flag on, room without hostmig");
    // and the scenario does make a statue with both on
    let on = hm_transcript(true, true);
    assert_ne!(on.0, off.0);
    assert!(on.1 > off.1 && on.2.contains("\"hostmig\"") && on.2.contains("\"ds_halted\":0"), "{}", on.2);
    assert!(!off.2.contains("hostmig"));
}

/// TEST-KIT35-5: the 3.5 and 3.1 room classes, as the relay sees them (HELLO `build_hash` = the first 8 bytes of the room class,
/// docs/v35/VERS-35.md section 3). The server has no class list of its own: the HOST's HELLO pins the room, so one 3.5 TEST relay serves every
/// 3.5 class (FreeBIOS 512239db..., the owner's BIOS 1e10abe1...) and refuses a 3.1 child (a2256438... / 2f6d7165...) with REJECT 4.
#[test]
fn kit35_5_a_31_class_child_is_refused_by_a_35_class_host_and_the_reverse() {
    const C35_FREE: [u8; 8] = [0x51, 0x22, 0x39, 0xdb, 0x14, 0x97, 0x1d, 0x2d];
    const C31_FREE: [u8; 8] = [0xa2, 0x25, 0x64, 0x38, 0x36, 0x1c, 0x8b, 0x44];
    const C35_OWNER: [u8; 8] = [0x1e, 0x10, 0xab, 0xe1, 0xfb, 0xd2, 0x8a, 0xea];
    const C31_OWNER: [u8; 8] = [0x2f, 0x6d, 0x71, 0x65, 0x76, 0xd2, 0xe2, 0x64];
    for (host, child, other) in [(C35_FREE, C35_FREE, C31_FREE), (C35_OWNER, C35_OWNER, C31_OWNER), (C31_FREE, C31_FREE, C35_FREE)] {
        // a child of the host's own class is admitted
        let mut net = e12_net(&[host, child], &[0, 1]);
        net.run(60_000);
        assert!(net.c(0).is_established() && net.c(1).is_established(), "same class: both admitted");
        assert!(!rejected_4(&net.take(1)));
        // a child of the other class gets REJECT 4 on its own link; the host is never refused
        let mut net = e12_net(&[host, other], &[0, 1]);
        net.run(60_000);
        assert!(net.c(0).is_established(), "the host keeps its seat");
        assert!(rejected_4(&net.take(1)), "the other class gets REJECT 4");
        assert!(!rejected_4(&net.take(0)));
    }
}
