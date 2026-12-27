//! B15 late fill (PLAN §8.1 ruling 103; `docs/v31/w1_B15_design.md`): relay
//! scenarios through real B2W/2 clients on an in-memory wire with a
//! per-station uplink delay. A station takes the next set it has, then
//! pushes its next input (the game builds its record after a successful
//! Step), once per 17 ms frame; a station that has no set stalls.

use std::collections::{BTreeMap, VecDeque};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};

use blt2_net::client::{Client, ClientConfig, ClientEvent};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{LPolicy, Relay, RelayConfig};

const SECRET: &[u8] = b"late fill secret";

struct Net {
    relay: Relay,
    clients: Vec<Client>,
    addrs: Vec<SocketAddr>,
    now: u64,
    events: Vec<Vec<ClientEvent>>,
    blocked: Vec<bool>,
    /// per-station client -> relay delay (in order per station)
    up_delay: Vec<u64>,
    up_last: Vec<u64>,
    uplink: VecDeque<(u64, usize, Vec<u8>)>,
}

fn addr(i: usize) -> SocketAddr {
    SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 7, 0, i as u8 + 1)), 21000)
}

impl Net {
    fn new(n: usize, cfg: RelayConfig) -> Net {
        let mut relay = Relay::new_seeded(cfg, 11);
        let members: Vec<(Ticket, u8, u8)> = (0..n as u8)
            .map(|s| (Ticket::dev(SECRET, "LATE", s), s, if s == 0 { 0 } else { 1 }))
            .collect();
        relay.open_room(1, "LATE", &members, 600_000_000, true);
        let clients = (0..n as u8)
            .map(|s| {
                let mut c = ClientConfig::new(Ticket::dev(SECRET, "LATE", s), 0x200 + s as u64, 10);
                c.mac = [0, 9, 0xBF, 0, 1, s];
                Client::new(c)
            })
            .collect();
        let mut net = Net {
            relay,
            clients,
            addrs: (0..n).map(addr).collect(),
            now: 1_000,
            events: vec![Vec::new(); n],
            blocked: vec![false; n],
            up_delay: vec![0; n],
            up_last: vec![0; n],
            uplink: VecDeque::new(),
        };
        net.run(50_000);
        assert!(net.clients.iter().all(|c| c.is_established()));
        net
    }

    fn step(&mut self) {
        let now = self.now;
        for i in 0..self.clients.len() {
            for d in self.clients[i].poll(now) {
                if self.blocked[i] {
                    continue;
                }
                let t = (now + self.up_delay[i]).max(self.up_last[i]);
                self.up_last[i] = t;
                self.uplink.push_back((t, i, d));
            }
        }
        let mut due: Vec<(u64, usize, Vec<u8>)> = Vec::new();
        self.uplink.retain(|x| {
            if x.0 <= now {
                due.push(x.clone());
                false
            } else {
                true
            }
        });
        due.sort_by_key(|x| x.0);
        for (_, i, d) in due {
            self.relay.on_datagram(now, self.addrs[i], &d);
        }
        self.relay.poll(now);
        self.relay.flush(now);
        for o in self.relay.take_out() {
            if let Some(i) = self.addrs.iter().position(|a| *a == o.dst) {
                if self.blocked[i] {
                    continue;
                }
                self.clients[i].on_datagram(now, &o.bytes);
                let ev = self.clients[i].take_events();
                self.events[i].extend(ev);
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

    fn r_records(&mut self, i: usize) -> Vec<Record> {
        std::mem::take(&mut self.events[i])
            .into_iter()
            .filter_map(|e| match e {
                ClientEvent::R(r) => Some(r),
                _ => None,
            })
            .collect()
    }
}

fn cfg(late: bool) -> RelayConfig {
    let mut c = RelayConfig::lan();
    c.strict = true;
    c.l_policy = LPolicy::Fixed(3);
    c.k1_statue = true;
    c.t_drop_us = 1_500_000;
    c.k1_drop_us = 1_000_000;
    c.late_fill = late;
    c.evlog = true;
    c
}

/// A 3-station room with DataSharing open (aids 0, 1, 2 = clients 0, 1, 2).
fn room(late: bool) -> (Net, Vec<u8>) {
    room_with(cfg(late))
}

fn room_with(c: RelayConfig) -> (Net, Vec<u8>) {
    let mut net = Net::new(3, c);
    let st = ParentState {
        bss_epoch: 1,
        state: parent_state::STARTED,
        entry_open: true,
        max_entry: 7,
        parent_max: 512,
        child_max: 48,
        mac: [0; 6],
    };
    net.clients[0].send_r(&Record::ParentState(st), true);
    net.run(5_000);
    for k in [1usize, 2] {
        let a = AssocReq {
            bss_epoch: 1,
            assoc_epoch: 0,
            req_id: 1,
            child_slot: NO_SLOT,
            mac: [0, 9, 0xBF, 0, 1, k as u8],
            ssid: [0; SSID_LEN],
        };
        net.clients[k].send_r(&Record::AssocReq(a), true);
    }
    net.run(5_000);
    let reqs: Vec<AssocReq> = net
        .r_records(0)
        .into_iter()
        .filter_map(|r| if let Record::AssocReq(a) = r { Some(a) } else { None })
        .collect();
    assert_eq!(reqs.len(), 2);
    let mut aids = vec![0u8; 3];
    for (n, a) in reqs.iter().enumerate() {
        let aid = n as u8 + 1;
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
        net.clients[0].send_r(&Record::AssocResp(resp), true);
        let k = a.mac[5] as usize;
        aids[k] = aid;
    }
    net.run(5_000);
    let d = DsOpen { ds_epoch: 1, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0x07, data_len: 32, l: 0, flags: 0, k: 0, j: 0 };
    net.clients[0].send_r(&Record::DsOpen(d), true);
    net.run(10_000);
    assert!(net.clients.iter().all(|c| c.ds.is_some()));
    (net, aids)
}

/// The battle-shaped record of station `aid` for its input `i`: TP released,
/// flag 0x09, `keys`, the member set on aid 0, the RNG word of the set it
/// lands in (L = 3: set i + 3).
fn rec(aid: u8, i: u64, keys: u16) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[6] = 3;
    v[0x08..0x0A].copy_from_slice(&keys.to_le_bytes());
    v[0x0A] = 0x09;
    v[0x0B] = if aid == 0 { 0x07 } else { 0 };
    v[0x0C..0x10].copy_from_slice(&(((i + 3) as u32).wrapping_mul(0x9E37_79B9) ^ 0x5D58).to_le_bytes());
    v
}

/// Run `frames` frames: every live station takes a set (if it has one) and
/// then pushes its next input with `keys(station, input index)`.
struct Run {
    sets: Vec<BTreeMap<u32, DsSet>>,
    stalls: Vec<u64>,
    frames: u64,
}

fn frames(net: &mut Net, aids: &[u8], n: u64, live: &[bool], keys: &dyn Fn(usize, u64) -> u16, run: &mut Run) {
    for _ in 0..n {
        for k in 0..net.clients.len() {
            if !live[k] {
                continue;
            }
            match net.clients[k].ds_take_set() {
                Some(set) => {
                    if let Some(ds) = net.clients[k].ds.as_ref() {
                        let i = ds.next_input();
                        net.clients[k].ds_push_input(rec(aids[k], i, keys(k, i)));
                    }
                    run.sets[k].insert(set.n, set);
                }
                None => run.stalls[k] += 1,
            }
            net.clients[k].frame();
        }
        net.run(17_000);
        run.frames += 1;
    }
}

fn new_run(n: usize) -> Run {
    Run { sets: vec![BTreeMap::new(); n], stalls: vec![0; n], frames: 0 }
}

/// Every station consumed the same set for every n it consumed (I4).
fn same_stream(run: &Run) -> usize {
    let mut common = 0;
    for (n, s0) in &run.sets[0] {
        for k in 1..run.sets.len() {
            if let Some(s) = run.sets[k].get(n) {
                assert_eq!((s.recv_bitmap, &s.data), (s0.recv_bitmap, &s0.data), "set {} differs at station {}", n, k);
                common += 1;
            }
        }
    }
    common
}

/// Keys of `aid` in the composed stream, by set n.
fn slot_keys(run: &Run, aid: u8) -> BTreeMap<u32, u16> {
    run.sets[0]
        .iter()
        .filter_map(|(n, s)| s.slot(aid).map(|r| (*n, u16::from_le_bytes([r[8], r[9]]))))
        .collect()
}

fn asserts(net: &Net) -> u64 {
    let c = &net.relay.counters;
    c.i1_asserts + c.i2_asserts + c.i3_asserts
}

/// Station 2's uplink is 120 ms late (L = 3 is 50 ms) for 1 s, with an A
/// tap of 4 frames inside: with late fill the good stations never stall
/// after the start, every station plays the same stream, station 2 is
/// substituted while it is late and its tap still shows; with it off the
/// whole room waits for station 2.
fn delayed_room(late: bool) -> (Net, Run, Vec<u8>) {
    delayed_room_with(cfg(late))
}

fn delayed_room_with(c: RelayConfig) -> (Net, Run, Vec<u8>) {
    let (mut net, aids) = room_with(c);
    let mut run = new_run(3);
    let tap = |k: usize, i: u64| -> u16 { if k == 2 && (40..44).contains(&i) { 1 } else { 0 } };
    frames(&mut net, &aids, 20, &[true; 3], &tap, &mut run);
    let before = run.stalls.clone();
    net.up_delay[2] = 120_000;
    frames(&mut net, &aids, 60, &[true; 3], &tap, &mut run);
    net.up_delay[2] = 0;
    frames(&mut net, &aids, 40, &[true; 3], &tap, &mut run);
    for k in 0..3 {
        run.stalls[k] -= before[k];
    }
    (net, run, aids)
}

#[test]
fn late_station_is_filled_and_the_room_keeps_pace() {
    let (net, run, aids) = delayed_room(true);
    assert_eq!(asserts(&net), 0);
    let lf = &net.relay.counters.late_fill;
    // the session is still open: the sequencer's counters
    let st = net.relay.ds_state_any(1);
    assert!(st.is_some());
    assert_eq!(lf.sessions, 0);
    // the good stations stall only while the delay starts (at most a frame or two)
    assert!(run.stalls[0] <= 2 && run.stalls[1] <= 2, "good stations stalled: {:?}", run.stalls);
    assert!(same_stream(&run) > 200);
    // station 2's tap (inputs 40..43 = sets 43..46, all late) shows in the stream
    let k2 = slot_keys(&run, aids[2]);
    let pressed: Vec<u32> = k2.iter().filter(|(_, k)| **k & 1 != 0).map(|(n, _)| *n).collect();
    assert!(!pressed.is_empty(), "the tap was lost");
    let edges = k2.iter().zip(k2.iter().skip(1)).filter(|((_, a), (_, b))| **a & 1 == 0 && **b & 1 != 0).count();
    assert_eq!(edges, 1, "exactly one press: {:?}", pressed);
}

/// C-DOKUNMA (P5, H-155): station 2 drags the stylus (TP written, touching,
/// a new point every input) while its uplink is 120 ms late for 1 s. With
/// late fill its sets are filled with its newest touch (held at that point),
/// the good stations keep pace, every station plays the same stream and no
/// set waits for `not_idle`; the stylus point in the stream only ever shows
/// points station 2 sent, never moving backwards in the drag (a substitute
/// shows the newest point received: the drag pauses there).
#[test]
fn touching_late_station_is_filled() {
    let (mut net, aids) = room_with(cfg(true));
    let mut run = new_run(3);
    let point = |i: u64| -> (u16, u16) { (20 + (i % 200) as u16, 30 + (i / 4 % 120) as u16) };
    let touch = |k: usize, i: u64| -> bool { k == 2 && i >= 10 };
    let step = |net: &mut Net, run: &mut Run, n: u64| {
        for _ in 0..n {
            for k in 0..3 {
                match net.clients[k].ds_take_set() {
                    Some(set) => {
                        if let Some(ds) = net.clients[k].ds.as_ref() {
                            let i = ds.next_input();
                            let mut r = rec(aids[k], i, 0);
                            if touch(k, i) {
                                let (x, y) = point(i);
                                r[0..8].copy_from_slice(&[x as u8, (x >> 8) as u8, y as u8, (y >> 8) as u8, 1, 0, 0, 0]);
                            }
                            net.clients[k].ds_push_input(r);
                        }
                        run.sets[k].insert(set.n, set);
                    }
                    None => run.stalls[k] += 1,
                }
                net.clients[k].frame();
            }
            net.run(17_000);
            run.frames += 1;
        }
    };
    step(&mut net, &mut run, 20);
    let before = run.stalls.clone();
    net.up_delay[2] = 120_000;
    step(&mut net, &mut run, 60);
    net.up_delay[2] = 0;
    step(&mut net, &mut run, 40);
    assert_eq!(asserts(&net), 0);
    assert!(same_stream(&run) > 200);
    let good: Vec<u64> = (0..2).map(|k| run.stalls[k] - before[k]).collect();
    assert!(good.iter().all(|s| *s <= 2), "good stations stalled: {:?}", good);
    let lf = &net.relay.counters.late_fill;
    assert_eq!(lf.waits_not_idle, 0, "{:?}", lf);
    let st = net.relay.ds_state_any(1);
    assert!(st.is_some());
    // station 2's slot: touching with TP written in every set after the drag
    // began, each point one it sent, the drag's index never going back
    let sent: BTreeMap<(u16, u16), u64> = (10..400u64).map(|i| (point(i), i)).collect();
    let mut last_i = 0u64;
    let mut held = 0u32;
    for (n, s) in &run.sets[0] {
        if *n < 3 + 10 {
            continue;
        }
        let r = s.slot(aids[2]).unwrap_or_else(|| panic!("set {} has no record of station 2", n));
        let t = u16::from_le_bytes([r[4], r[5]]);
        assert_eq!((t, r[0x0A] & 0x01), (1, 1), "set {} not touching", n);
        let p = (u16::from_le_bytes([r[0], r[1]]), u16::from_le_bytes([r[2], r[3]]));
        let i = *sent.get(&p).unwrap_or_else(|| panic!("set {}: a point station 2 never sent: {:?}", n, p));
        assert!(i >= last_i, "set {}: the drag went back {} -> {}", n, last_i, i);
        if i != *n as u64 - 3 {
            held += 1;   // a substitute: an older point than this set's own input
        }
        last_i = i;
    }
    assert!(held > 10, "sets filled with an older point (substitutes): {}", held);
    println!("touching late station: {} sets filled with its newest point, waits {:?}", held, net.relay.counters.late_fill);
}

#[test]
fn flag_off_waits_for_the_late_station() {
    let (net, run, _) = delayed_room(false);
    assert_eq!(asserts(&net), 0);
    assert!(net.relay.counters.late_fill.is_zero());
    // the whole room stalls while station 2 is late
    assert!(run.stalls[0] >= 5 && run.stalls[1] >= 5, "lockstep should stall everyone: {:?}", run.stalls);
    same_stream(&run);
    // the stats JSON has no late-fill entry with the flag off
    let j = serde_json::to_string(&net.relay.snapshot().counters).unwrap();
    assert!(!j.contains("late_fill"), "{}", j);
}

/// Nobody's input arrives (every uplink held): no set is composed from
/// substitutes only, the room waits and resumes with the real inputs.
#[test]
fn nobody_arrived_waits() {
    let (mut net, aids) = room(true);
    let mut run = new_run(3);
    let k0 = |_: usize, _: u64| 0u16;
    frames(&mut net, &aids, 20, &[true; 3], &k0, &mut run);
    let newest = net.relay.ds_state(1).unwrap().0.unwrap();
    net.up_delay = vec![200_000; 3];
    frames(&mut net, &aids, 6, &[true; 3], &k0, &mut run);
    // no input arrived during these 6 frames' 100 ms: only what was in flight composed
    let mid = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(mid <= newest + 1, "{} -> {}", newest, mid);
    net.up_delay = vec![0; 3];
    frames(&mut net, &aids, 40, &[true; 3], &k0, &mut run);
    assert_eq!(asserts(&net), 0);
    same_stream(&run);
    // the held inputs all arrived together: nothing had to be substituted
    // except what the deadline closed after the first of them arrived
    let snap = net.relay.snapshot();
    assert!(snap.counters.ds_halted == 0);
}

/// K1: a silent station is substituted for `late_stale` inputs, then the set
/// waits; the K1 drop makes it a statue and the room goes on.
#[test]
fn silent_station_waits_after_the_cap_then_becomes_a_statue() {
    let (mut net, aids) = room(true);
    let mut run = new_run(3);
    let k0 = |_: usize, _: u64| 0u16;
    frames(&mut net, &aids, 20, &[true; 3], &k0, &mut run);
    let at = net.relay.ds_state(1).unwrap().0.unwrap();
    // the outage starts: what the station sent in the last 150 ms is still on the wire and never arrives (a full silence),
    // so the relay's newest ack of it is about nine sets behind the newest composed set
    net.uplink.retain(|x| x.1 != 2);
    net.blocked[2] = true;
    // 30 sets filled (the good stations' pace, 0.5 s), then the room waits
    frames(&mut net, &aids, 42, &[true, true, false], &k0, &mut run);
    let capped = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(capped >= at + 29 && capped <= at + 34, "{} -> {}", at, capped);
    frames(&mut net, &aids, 10, &[true, true, false], &k0, &mut run);
    assert_eq!(net.relay.ds_state(1).unwrap().0.unwrap(), capped, "the set waits after the staleness cap");
    // the K1 drop (1 s of silence) makes station 2 a statue; sets continue
    frames(&mut net, &aids, 60, &[true, true, false], &k0, &mut run);
    let after = net.relay.ds_state(1).unwrap().0.unwrap();
    assert!(after > capped + 20, "sets continue after the statue: {} -> {}", capped, after);
    assert_eq!(net.relay.counters.k1_statues, 1);
    assert_eq!(net.relay.counters.ds_halted, 0);
    assert_eq!(asserts(&net), 0);
    assert!(net.relay.counters.late_fill.waits_stale >= 1);
    same_stream(&run);
}

/// The event log's `late_fill` record at the session's close: per member the
/// substitutes, late inputs and carried presses.
#[test]
fn evlog_records_substitutions_per_member() {
    let (mut net, _run, aids) = delayed_room(true);
    let _ = net.relay.evlog.take();
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.clients[0].send_r(&Record::ParentState(reset), true);
    net.run(20_000);
    let (evs, _) = net.relay.evlog.take();
    let lf: Vec<_> = evs.iter().filter(|e| e.ev == "late_fill").collect();
    assert_eq!(lf.len(), 1, "{:?}", evs.iter().map(|e| e.ev).collect::<Vec<_>>());
    let f: BTreeMap<&str, &serde_json::Value> = lf[0].f.iter().map(|(k, v)| (*k, v)).collect();
    let members = f["members"].as_array().unwrap();
    assert_eq!(members.len(), 3);
    let m2 = members.iter().find(|m| m["aid"] == aids[2]).unwrap();
    assert!(m2["subst"].as_u64().unwrap() > 10, "{}", m2);
    assert!(m2["late"].as_u64().unwrap() > 10, "{}", m2);
    assert_eq!(m2["slot"], 2);
    let m0 = members.iter().find(|m| m["aid"] == 0).unwrap();
    assert_eq!(m0["slot"], 0);
    assert!(f["subst"].as_u64().unwrap() >= m2["subst"].as_u64().unwrap());
    let c = &net.relay.counters.late_fill;
    assert_eq!(c.sessions, 1);
    assert!(c.substituted > 10 && c.late_inputs > 10);
    let j = serde_json::to_string(&net.relay.snapshot().counters).unwrap();
    assert!(j.contains("\"late_fill\""));
}

/// NET-L (`--late-log v2`, L26-3 / O8 + O9): the session record is
/// `late_fill2` with compact member rows (slot, aid, subst, late, carried,
/// run_max, sub, age50, age_max, lat50, lat90, lat_n) and no v1 record.
#[test]
fn netl_v2_session_record_has_rows_age_and_lateness() {
    let mut c = cfg(true);
    c.late_log_v2 = true;
    let (mut net, _run, aids) = delayed_room_with(c);
    let _ = net.relay.evlog.take();
    let reset = ParentState { bss_epoch: 1, state: parent_state::RESET, entry_open: false, max_entry: 0, parent_max: 0, child_max: 0, mac: [0; 6] };
    net.clients[0].send_r(&Record::ParentState(reset), true);
    net.run(20_000);
    let (evs, _) = net.relay.evlog.take();
    assert!(evs.iter().all(|e| e.ev != "late_fill" && e.ev != "late_fill_w"));
    let lf: Vec<_> = evs.iter().filter(|e| e.ev == "late_fill2").collect();
    assert_eq!(lf.len(), 1);
    let line = lf[0].line("netl0001");
    assert!(line.len() <= blt2_net::evlog::LINE_MAX_LATE2 && !line.contains("\"cut\""), "{}", line);
    let f: BTreeMap<&str, &serde_json::Value> = lf[0].f.iter().map(|(k, v)| (*k, v)).collect();
    assert_eq!(f["mv"], 2);
    let rows = f["m"].as_array().unwrap();
    assert_eq!(rows.len(), 3);
    let col = |r: &serde_json::Value, c: &str| r[blt2_net::relay::latefill::MEMBER_COLS_V2.iter().position(|x| *x == c).unwrap()].clone();
    let r2 = rows.iter().find(|r| col(r, "aid") == aids[2]).unwrap();
    assert_eq!(col(r2, "slot"), 2);
    let sub = col(r2, "subst").as_u64().unwrap();
    assert!(sub > 10, "{}", r2);
    assert_eq!(col(r2, "sub").as_u64().unwrap(), sub, "session columns: {}", r2);
    // 120 ms uplink at L = 3: keys a few inputs old, real inputs ~70-120 ms after their set closed
    let age = col(r2, "age50").as_u64().unwrap();
    assert!(age >= 1 && age <= 10, "{}", r2);
    let lat_n = col(r2, "lat_n").as_u64().unwrap();
    assert!(lat_n > 10 && lat_n <= col(r2, "late").as_u64().unwrap(), "{}", r2);
    let lat50 = col(r2, "lat50").as_u64().unwrap();
    assert!(lat50 > 20 && lat50 < 200, "{}", r2);
    // a member never substituted: null quantiles, 0 counts
    let r0 = rows.iter().find(|r| col(r, "aid") == 0).unwrap();
    if col(r0, "subst") == 0 {
        assert!(col(r0, "age50").is_null() && col(r0, "lat50").is_null() && col(r0, "lat_n") == 0, "{}", r0);
    }
    assert_eq!(net.relay.counters.late_fill.sessions, 1);
}

/// NET-L v2: `late_fill_w2` every 10 s with the window's substitutes; the
/// windows add up to the session total.
#[test]
fn netl_v2_window_records_add_up() {
    let mut c = cfg(true);
    c.late_log_v2 = true;
    let (mut net, aids) = room_with(c);
    let mut run = new_run(3);
    let k0 = |_: usize, _: u64| 0u16;
    for k in 0..4 {
        net.up_delay[2] = if k % 2 == 0 { 120_000 } else { 0 };
        frames(&mut net, &aids, 200, &[true; 3], &k0, &mut run);
    }
    assert_eq!(asserts(&net), 0);
    same_stream(&run);
    let (evs, _) = net.relay.evlog.take();
    let ws: Vec<_> = evs.iter().filter(|e| e.ev == "late_fill_w2").collect();
    assert!(ws.len() >= 1, "{:?}", evs.iter().map(|e| e.ev).collect::<Vec<_>>());
    assert!(evs.iter().all(|e| e.ev != "late_fill_w"));
    let cols = blt2_net::relay::latefill::MEMBER_COLS_V2;
    let at = |c: &str| cols.iter().position(|x| *x == c).unwrap();
    let mut sum = 0u64;
    let mut last_total = 0u64;
    for w in &ws {
        assert!(w.line("netl0001").len() <= blt2_net::evlog::LINE_MAX_LATE2);
        let f: BTreeMap<&str, &serde_json::Value> = w.f.iter().map(|(k, v)| (*k, v)).collect();
        let r2 = f["m"].as_array().unwrap().iter().find(|r| r[at("aid")] == aids[2]).unwrap().clone();
        sum += r2[at("sub")].as_u64().unwrap();
        last_total = r2[at("subst")].as_u64().unwrap();
        assert_eq!(sum, last_total, "windows add up: {}", r2);
    }
    assert!(last_total > 10);
}

/// NET-L v2: eight members with the counters of a 12-hour session fit the
/// 1024-byte line.
#[test]
fn netl_v2_eight_members_fit_the_line() {
    let rows: Vec<serde_json::Value> = (0..8u8)
        .map(|a| serde_json::json!([a, a, 2_592_000u64, 2_592_000u64, 99_999u64, 999_999u64, 9_999u64, 31, 31, 1020, 1020, 2_592_000u64]))
        .collect();
    let mut waits = serde_json::Map::new();
    for k in ["no_record", "not_idle", "set_busy", "stale"] {
        waits.insert(k.into(), 999_999u64.into());
    }
    let f = vec![
        ("ds", 1_795_721_814u64.into()),
        ("w", 4_320u32.into()),
        ("sets", 9_999_999u64.into()),
        ("subst", 9_999_999u64.into()),
        ("late", 9_999_999u64.into()),
        ("carried", 999_999u64.into()),
        ("carry_unknown", 99_999u64.into()),
        ("waits", serde_json::Value::Object(waits)),
        ("mv", 2.into()),
        ("m", serde_json::Value::Array(rows)),
    ];
    for kind in ["late_fill_w2", "late_fill2"] {
        let e = blt2_net::evlog::Ev::new(1_795_721_957_219, Some("ODA-1234".into()), Some(4_000_000_000), kind, f.clone());
        let line = e.line("46adf7a8");
        assert!(!line.contains("\"cut\""), "{} bytes: {}", line.len(), line);
    }
    // v1 with four members was cut (L26-3)
    let members: Vec<serde_json::Value> = (0..4u8)
        .map(|a| serde_json::json!({"slot": a, "aid": a, "subst": 36_882u64, "late": 36_881u64, "carried": 0, "run_max": 3_607u64}))
        .collect();
    let mut f1: Vec<(&'static str, serde_json::Value)> = f[..8].to_vec();
    f1.retain(|(k, _)| *k != "mv");
    f1.push(("members", serde_json::Value::Array(members)));
    let e = blt2_net::evlog::Ev::new(1_795_721_957_219, Some("ODA-004".into()), Some(3), "late_fill_w", f1);
    assert!(e.line("46adf7a8").contains("\"cut\""));
}

/// NET-L2: `--late-stale 60` (1 s) must never let a silent station fall out of the resend window (RESEND_WINDOW = 64 sets).
/// The room fills for a silent station while its newest real input is at most `stale` inputs old, but the set ring keeps
/// only 64 sets, so a station whose acks stopped D sets behind the newest composed set can be sent the sets it missed only
/// while D + (sets composed since) < 64; past that the relay halted the match ("window_overrun", seen with real apps on
/// the local relay: a link silence of about 1.4 s, `--late-stale 60`, L = 5). The guard (`LATE_RING_GUARD`) makes the set
/// wait instead, as at the cap. The live K1 timings are used (the statue only after 4.5 s). The station's last acks never
/// arrive (an outage starts with 150 ms on the wire), so its newest ack is about nine sets behind. `silence` frames of full
/// silence, then it returns. Returns the sets composed during the silence.
fn silence_run(stale: u64, silence: u64) -> (Net, Run, u64, u64) {
    let mut c = cfg(true);
    c.late_stale = stale;
    c.t_drop_us = 5_000_000;
    c.k1_drop_us = 4_500_000;
    let (mut net, aids) = room_with(c);
    let mut run = new_run(3);
    let k0 = |_: usize, _: u64| 0u16;
    net.up_delay[2] = 150_000;
    frames(&mut net, &aids, 40, &[true; 3], &k0, &mut run);
    let at = net.relay.ds_state(1).unwrap().0.unwrap();
    net.uplink.retain(|x| x.1 != 2);
    net.blocked[2] = true;
    frames(&mut net, &aids, silence, &[true; 3], &k0, &mut run);
    let during = net.relay.ds_state(1).unwrap().0.unwrap() - at;
    net.blocked[2] = false;
    frames(&mut net, &aids, 200, &[true; 3], &k0, &mut run);
    (net, run, at, during)
}

#[test]
fn stale_60_silence_stops_composing_before_the_resend_window_overruns() {
    for silence in [50u64, 60, 66, 75, 90, 120] {
        let (net, run, at, during) = silence_run(60, silence);
        let c = &net.relay.counters;
        // sets composed for the silent station: never more than the ring can still resend (64 less the guard of 8)
        assert!(during <= blt2_net::dsseq::RESEND_WINDOW - 8, "silence of {} frames: {} sets composed for a silent station", silence, during);
        assert_eq!(c.ds_window_overrun, 0, "silence of {} frames overran the resend window", silence);
        assert_eq!(c.ds_halted, 0, "silence of {} frames halted the match", silence);
        assert_eq!(asserts(&net), 0);
        assert_eq!(c.k1_statues, 0, "no statue below 4.5 s");
        // the station is back in the stream (it consumes one set per frame, so it stays the silence's worth behind): it
        // consumed sets well past the silence, and every station saw the same sets
        let last = *run.sets[2].keys().next_back().unwrap() as u64;
        assert!(last > at + 100, "station 2 did not come back after {} frames (last set {}, at {})", silence, last, at);
        assert!(same_stream(&run) > 300);
    }
}

/// The default cap (30) was and stays safe (control for the test above).
#[test]
fn stale_30_silence_stays_inside_the_resend_window() {
    for silence in [50u64, 90, 120] {
        let (net, run, _, during) = silence_run(30, silence);
        assert!(during <= 40, "{}", during);
        assert_eq!(net.relay.counters.ds_window_overrun, 0);
        assert_eq!(net.relay.counters.ds_halted, 0);
        assert!(same_stream(&run) > 300);
    }
}
