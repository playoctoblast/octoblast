//! 3.6 SEED-KUYRUK (H-304, `docs/v36/SEED-KUYRUK.md`): a seed session can no longer grow the relay's heap without
//! bound. The floods of the v36-dogrula-241560f0 probe (PROBE-18 P1, P2, P7, P11), against the real relay on the
//! simulated network (`fuzzing_spect::SpectNet`):
//!
//! - a newcomer that floods READY (acking or not): one READY_BAD, then the second stray READY is a protocol error
//!   (BYE PROTOCOL); before the fix every READY queued one STATUS (~182 B each, never freed, session kept);
//! - an uploader that floods refused OPENs and never acks: its seed queue reaches `SEED_QUEUE_MAX` and the session is
//!   dropped with BYE QUEUE_CAP; an uploader that acks drains its STATUS records and stays flat;
//! - a granted newcomer that never acks while a base is on its way (slow-loris): its queue holds the container items
//!   only, the heap stays flat, an honest newcomer next to it gets the base;
//! - one stray READY per state is still answered READY_BAD (DURUM-ROLE's behaviour), and the right READY after it is
//!   READY_OK.
//!
//! The heap figures are the whole test process's live bytes (a counting global allocator), measured against a control
//! window of the same length without the flood; the clients' own received-record lists are cleared as they go, so the
//! figures are the relay's. `SEED_FLOOD_MEASURE=1` prints them and skips the asserts (to measure an unfixed tree).

use std::alloc::{GlobalAlloc, Layout, System};
use std::sync::atomic::{AtomicIsize, Ordering::Relaxed};

use sha2::{Digest, Sha256};

use blt2_net::fuzzing_spect::{spect_addr, SpectNet, PROBE_WATCH8};
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::bye_reason;
use blt2_net::relay::RelayConfig;
use blt2_net::seed_wire::*;
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

struct Count;
static LIVE: AtomicIsize = AtomicIsize::new(0);
unsafe impl GlobalAlloc for Count {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 {
        let p = System.alloc(l);
        if !p.is_null() {
            LIVE.fetch_add(l.size() as isize, Relaxed);
        }
        p
    }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) {
        System.dealloc(p, l);
        LIVE.fetch_sub(l.size() as isize, Relaxed);
    }
    unsafe fn realloc(&self, p: *mut u8, l: Layout, n: usize) -> *mut u8 {
        let q = System.realloc(p, l, n);
        if !q.is_null() {
            LIVE.fetch_add(n as isize - l.size() as isize, Relaxed);
        }
        q
    }
}
#[global_allocator]
static A: Count = Count;

/// The heap is process-wide: the tests of this file run one at a time.
static SERIAL: std::sync::Mutex<()> = std::sync::Mutex::new(());

fn live() -> isize {
    LIVE.load(Relaxed)
}

fn measure_only() -> bool {
    std::env::var_os("SEED_FLOOD_MEASURE").is_some()
}

const HOST: u8 = 0;
const NEW: u8 = 1;
const NEW2: u8 = 3;

fn rc() -> RelayConfig {
    let mut c = RelayConfig::dedicated();
    c.spectate = true;
    c.rejoin = true;
    c.takeover = true;
    c.seed = true;
    c
}

fn probe(seed: u64, secs: f64) -> ProbeConfig {
    ProbeConfig { stations: 3, lobby_secs: 2.0, run_secs: secs, seed, ..Default::default() }
}

fn ticket(i: u8) -> Ticket {
    Ticket::dev(b"durum-role seed test", "SEED", i)
}

fn client(net: &mut SpectNet, i: u8, req: Option<SpecReq>, no_ack: bool) {
    let mut c = SpectClientConfig::new(ticket(i), 0x7100_0000 + i as u64 * 31 + 1, blt2_net::util::unix_ms() + i as u64, PROBE_WATCH8, [0; 20]);
    match req {
        Some(q) => c.req = q,
        None => c.no_req = true,
    }
    c.no_ack = no_ack;
    let idx = i as usize;
    while net.specs.len() <= idx {
        net.specs.push(None);
        net.spec_addrs.push(spect_addr(net.spec_addrs.len(), 0));
        net.spec_blocked.push(false);
    }
    net.spec_addrs[idx] = spect_addr(idx, 0);
    net.specs[idx] = Some(SpectClient::new(c));
}

fn next_session() -> SpecReq {
    SpecReq { flags: req_flags::NEXT_SESSION, codecs: 1, resume_epoch: 0, resume_n: 0 }
}

fn net_with_host(seed: u64, secs: f64, host_no_ack: bool) -> SpectNet {
    let mut net = SpectNet::new(&probe(seed, secs), rc(), true);
    net.run_secs(3.0);
    assert!(net.relay.seed_ds_epoch(net.room).is_some(), "the match runs");
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, HOST, ticket(HOST)));
    assert!(net.relay.seed_role(now, net.room, HOST, seed_role::HOST));
    client(&mut net, HOST, None, host_no_ack);
    net.run_secs(0.3);
    assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
    net
}

fn newcomer(net: &mut SpectNet, i: u8, r: u8, no_ack: bool, req: Option<SpecReq>) {
    let now = net.now;
    assert!(net.relay.add_rejoiner(now, net.room, i, ticket(i), TAKE_AID));
    assert!(net.relay.seed_role(now, net.room, i, r));
    client(net, i, req, no_ack);
    net.run_secs(0.3);
    assert_eq!(net.spec(i as usize).state, SpectClientState::Established);
}

/// A B2DZ v1 container of `size` bytes (the room's ROM: all-zero SHA-1), as tests/seed.rs builds it.
fn boxc(kind: u8, pt: u8, key: (u32, u32), base: (u32, u32), size: usize, fill: u8, base_sha: Option<[u8; 32]>) -> Vec<u8> {
    let game = "0".repeat(40);
    let mut b = vec![0u8; 112];
    b[..4].copy_from_slice(b"B2DZ");
    b[4..6].copy_from_slice(&1u16.to_le_bytes());
    b[6..8].copy_from_slice(&((112 + 8 + 40) as u16).to_le_bytes());
    b[8] = kind;
    b[9] = pt;
    b[12..16].copy_from_slice(&key.0.to_le_bytes());
    b[16..20].copy_from_slice(&key.1.to_le_bytes());
    b[24..56].copy_from_slice(&[fill; 32]);
    b[56..60].copy_from_slice(&base.0.to_le_bytes());
    b[60..64].copy_from_slice(&base.1.to_le_bytes());
    if let Some(s) = base_sha {
        b[64..96].copy_from_slice(&s);
    }
    b[104] = 4;
    b[105] = 4;
    b[106] = 40;
    b.extend_from_slice(b"st01cl01");
    b.extend_from_slice(game.as_bytes());
    let mut x = fill as u32 | 1;
    while b.len() < size {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        b.push(x as u8);
    }
    b.truncate(size);
    b[108..112].copy_from_slice(&(size as u32).to_le_bytes());
    b
}

fn open_of(data: &[u8], kind: u8, pt: u8, key: (u32, u32), base: (u32, u32), xfer: u32) -> SeedOpen {
    SeedOpen {
        box_kind: kind,
        point: pt,
        xfer,
        ds_epoch: key.0,
        n: key.1,
        size: data.len() as u32,
        sha256: Sha256::digest(data).into(),
        base_epoch: base.0,
        base_n: base.1,
        watch8: PROBE_WATCH8,
    }
}

fn send_box(net: &mut SpectNet, i: u8, o: &SeedOpen, d: &[u8]) -> u8 {
    let mut recs = vec![SeedRec::Open(o.clone())];
    for (k, c) in d.chunks(SEED_DATA_MAX).enumerate() {
        recs.push(SeedRec::Data { xfer: o.xfer, offset: (k * SEED_DATA_MAX) as u32, data: c.to_vec() });
    }
    recs.push(SeedRec::End { xfer: o.xfer, size: d.len() as u32 });
    let mut k = 0;
    let t_end = net.now + 30_000_000;
    while net.now < t_end {
        while k < recs.len() && net.spec(i as usize).send_seed(&recs[k]) {
            k += 1;
        }
        net.run_secs(0.002);
        if k == recs.len() {
            let got = net.spec(i as usize).seeds.iter().rev().find_map(|r| match r {
                SeedRec::Status { code, xfer, .. } if *xfer == o.xfer => Some(*code),
                _ => None,
            });
            if let Some(c) = got {
                return c;
            }
        }
    }
    panic!("no STATUS for xfer {}", o.xfer);
}

fn statuses(c: &SpectClient) -> Vec<u8> {
    c.seeds.iter().filter_map(|r| if let SeedRec::Status { code, .. } = r { Some(*code) } else { None }).collect()
}

/// Run `secs` of simulated time, calling `flood` before every 5 ms step; the clients' received records are dropped as
/// they come (so the heap figure is the relay's). Returns the live-heap change.
fn window(net: &mut SpectNet, secs: f64, mut flood: impl FnMut(&mut SpectNet)) -> isize {
    let m0 = live();
    let t_end = net.now + (secs * 1e6) as u64;
    while net.now < t_end {
        flood(net);
        net.run_secs(0.005);
        for c in net.specs.iter_mut().flatten() {
            c.seeds.clear();
            c.seeds.shrink_to_fit();
        }
    }
    live() - m0
}

const FLOOD_SECS: f64 = 19.0;

/// PROBE-18 P1 / P11: a newcomer that floods READY. Before: 200,000 READYs = +36.5 MB (182.6 B each), session kept.
#[test]
fn a_ready_flood_ends_the_newcomer_session() {
    let _g = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    for no_ack in [true, false] {
        // control: the same window, the same newcomer, no flood
        let mut ctl = net_with_host(101, 400.0, false);
        newcomer(&mut ctl, NEW, seed_role::ASKED, no_ack, None);
        let control = window(&mut ctl, FLOOD_SECS, |_| {});
        drop(ctl);

        let mut net = net_with_host(101, 400.0, false);
        newcomer(&mut net, NEW, seed_role::ASKED, no_ack, None);
        net.run_secs(0.5);
        let p0 = net.relay.spect_counters().drop_protocol;
        let mut sent = 0u64;
        let grew = window(&mut net, FLOOD_SECS, |net| {
            while sent < 200_000 && net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: 9, n: sent as u32 }) {
                sent += 1;
            }
        });
        let st = net.spec(NEW as usize).state.clone();
        let dp = net.relay.spect_counters().drop_protocol - p0;
        let c = net.relay.seed_counters().clone();
        println!(
            "READY flood no_ack={}: {} READYs queued by the client in {} s; relay STATUS records out {}; heap {:+} bytes \
             (control {:+}); client {:?}; protocol drops {}",
            no_ack, sent, FLOOD_SECS, c.records_out, grew, control, st, dp
        );
        if measure_only() {
            continue;
        }
        assert_eq!(st, SpectClientState::Closed(bye_reason::PROTOCOL), "the second stray READY ends the session");
        assert_eq!(dp, 1);
        assert!(c.records_out <= 1, "at most one READY_BAD (none if the second READY came in the same datagram)");
        assert!(grew - control < 256 << 10, "bounded: {} vs control {}", grew, control);
        // the room goes on: the uploader and the match are untouched
        assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
        assert!(net.relay.seed_ds_epoch(net.room).is_some());
    }
}

/// PROBE-18 P2: an uploader that floods refused OPENs (wrong epoch) and never acks. Before: 100,000 OPENs = +18.7 MB
/// (186.8 B each), session kept.
#[test]
fn a_refused_open_flood_without_acks_hits_the_queue_cap() {
    let _g = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let mut ctl = net_with_host(102, 400.0, true);
    let control = window(&mut ctl, FLOOD_SECS, |_| {});
    drop(ctl);

    let mut net = net_with_host(102, 400.0, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let b = boxc(box_kind::FULL, point::R, (ep + 1, 5), (0, 0), 200, 1, None);
    let q0 = net.relay.spect_counters().drop_queue_cap;
    let mut sent = 0u32;
    let grew = window(&mut net, FLOOD_SECS, |net| {
        while sent < 100_000 && net.spec(HOST as usize).send_seed(&SeedRec::Open(open_of(&b, box_kind::FULL, point::R, (ep + 1, 5), (0, 0), sent))) {
            sent += 1;
        }
    });
    let st = net.spec(HOST as usize).state.clone();
    let dq = net.relay.spect_counters().drop_queue_cap - q0;
    let c = net.relay.seed_counters().clone();
    println!(
        "refused-OPEN flood (no acks): {} OPENs queued by the client; relay opens {} refused {:?} records out {}; heap {:+} \
         bytes (control {:+}); uploader {:?}; queue-cap drops {}",
        sent, c.opens, c.refused, c.records_out, grew, control, st, dq
    );
    if measure_only() {
        return;
    }
    assert_eq!(st, SpectClientState::Closed(bye_reason::QUEUE_CAP));
    assert_eq!(dq, 1);
    // what the relay queued at most: the link's R window (512) + SEED_QUEUE_MAX, then the drop
    // (+ what arrived before the next flush: at most the client's own R window)
    assert!(c.opens <= 512 + SEED_QUEUE_MAX as u64 + 512, "{} OPENs processed", c.opens);
    assert!(grew - control < 256 << 10, "bounded: {} vs control {}", grew, control);
    assert_eq!(net.relay.seed_bytes(None), 0);
    assert!(net.relay.seed_ds_epoch(net.room).is_some(), "the match goes on");
}

/// An uploader that floods refused OPENs and acks: its STATUS records drain, the heap stays flat, nothing is dropped.
#[test]
fn a_refused_open_flood_with_acks_stays_flat() {
    let _g = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let mut ctl = net_with_host(103, 400.0, false);
    let control = window(&mut ctl, FLOOD_SECS, |_| {});
    drop(ctl);

    let mut net = net_with_host(103, 400.0, false);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let b = boxc(box_kind::FULL, point::R, (ep + 1, 5), (0, 0), 200, 1, None);
    let mut sent = 0u32;
    let grew = window(&mut net, FLOOD_SECS, |net| {
        while sent < 100_000 && net.spec(HOST as usize).send_seed(&SeedRec::Open(open_of(&b, box_kind::FULL, point::R, (ep + 1, 5), (0, 0), sent))) {
            sent += 1;
        }
    });
    let c = net.relay.seed_counters().clone();
    println!(
        "refused-OPEN flood (acking): {} OPENs; relay opens {} records out {}; heap {:+} bytes (control {:+}); uploader {:?}",
        sent, c.opens, c.records_out, grew, control, net.spec(HOST as usize).state
    );
    if measure_only() {
        return;
    }
    assert!(c.opens > 10_000, "the flood ran: {}", c.opens);
    assert!(grew - control < 256 << 10, "flat: {} vs control {}", grew, control);
    assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
}

/// PROBE-18 P7: a granted newcomer that never acks while a 1.4 MB base is on its way, next to an honest one. Its seed
/// queue holds container items only; the heap stays flat once its link's window is full (against the same run with the
/// newcomer acking); the honest one gets the base; nobody is dropped.
#[test]
fn a_non_acking_newcomer_keeps_a_bounded_queue() {
    let _g = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let run = |slow_no_ack: bool| {
        let mut net = net_with_host(401, 120.0, false);
        let ep = net.relay.seed_ds_epoch(net.room).unwrap();
        let r1 = (ep, 100);
        let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 1_400_000, 3, None);
        assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
        newcomer(&mut net, NEW, seed_role::OWN, slow_no_ack, Some(next_session()));
        newcomer(&mut net, NEW2, seed_role::OWN, false, Some(next_session()));
        // the honest newcomer's base (~7 s at 192 KiB/s); by then the slow one's window is full
        let mut got = false;
        let t0 = net.now;
        while net.now < t0 + 30_000_000 && !got {
            net.run_secs(0.1);
            got = net.spec(NEW2 as usize).seeds.iter().any(|r| matches!(r, SeedRec::End { .. }));
        }
        let t_got = (net.now - t0) as f64 / 1e6;
        let a = window(&mut net, 10.0, |_| {});
        let b = window(&mut net, 20.0, |_| {});
        let st = net.spec(NEW as usize).state.clone();
        let joiner = net.relay.seed_joiner(net.room, NEW);
        let dq = net.relay.spect_counters().drop_queue_cap;
        println!(
            "newcomer no_ack={}: honest base after {:.1} s; heap {:+} bytes in the next 10 s, {:+} in the 20 s after; the \
             newcomer {:?} ({:?}); queue-cap drops {}",
            slow_no_ack, t_got, a, b, st, joiner, dq
        );
        (got, b, st, dq)
    };
    let (_, b_ctl, _, _) = run(false);
    let (got, b, st, dq) = run(true);
    if measure_only() {
        return;
    }
    assert!(got, "the honest newcomer got the base");
    assert!(b - b_ctl < 256 << 10, "flat: {:+} vs {:+} with acks", b, b_ctl);
    assert_eq!(st, SpectClientState::Established);
    assert_eq!(dq, 0, "a container in flight is not over the cap");
}

/// One stray READY per state is still answered (READY_BAD), the state moving on allows another, and the right READY is
/// READY_OK: the honest paths of DURUM-ROLE are unchanged.
#[test]
fn one_stray_ready_per_state_is_answered() {
    let _g = SERIAL.lock().unwrap_or_else(|e| e.into_inner());
    let mut net = net_with_host(601, 120.0, false);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 30_000, 3, None);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    newcomer(&mut net, NEW, seed_role::ASKED, false, Some(next_session()));
    // asked: one stray READY -> READY_BAD
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: ep, n: 1 }));
    net.run_secs(0.3);
    let now = net.now;
    assert!(net.relay.seed_answer(now, net.room, NEW, true));
    net.run_secs(0.3);
    // waiting (granted): the state moved, one more stray READY is answered
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: ep, n: 2 }));
    net.run_secs(0.3);
    let j1 = (ep, 400);
    let delta = boxc(box_kind::DELTA, point::J, j1, r1, 4_000, 4, Some([3; 32]));
    assert_eq!(send_box(&mut net, HOST, &open_of(&delta, box_kind::DELTA, point::J, j1, r1, 2), &delta), status::STORED);
    net.run_secs(2.0);
    // target: a wrong key once, then its own
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: ep, n: 3 }));
    net.run_secs(0.3);
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: j1.0, n: j1.1 }));
    net.run_secs(0.3);
    let st = statuses(net.spec(NEW as usize));
    println!("one stray READY per state: statuses {:?}, joiner {:?}", st, net.relay.seed_joiner(net.room, NEW));
    assert_eq!(st, vec![status::READY_BAD, status::GRANTED, status::READY_BAD, status::READY_BAD, status::READY_OK]);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("ready"));
    assert_eq!(net.spec(NEW as usize).state, SpectClientState::Established);
    assert_eq!(net.relay.spect_counters().drop_protocol, 0);
    // ready: a duplicate READY is a stray one (READY_BAD), a second one ends the session
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: j1.0, n: j1.1 }));
    assert!(net.spec(NEW as usize).send_seed(&SeedRec::Ready { ds_epoch: j1.0, n: j1.1 }));
    net.run_secs(0.5);
    assert_eq!(net.spec(NEW as usize).state, SpectClientState::Closed(bye_reason::PROTOCOL));
    assert_eq!(net.relay.spect_counters().drop_protocol, 1);
}
