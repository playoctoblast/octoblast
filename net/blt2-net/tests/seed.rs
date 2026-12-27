//! 3.6 DURUM-ROLE (`docs/v36/DURUM-ROLE.md`): the relay's round-start state transfer (SPEC_SEED) against a running
//! room of synthetic members (`fuzzing_spect::SpectNet`, the spectator core's harness).
//!
//! - the uploader's containers are stored (R = base, J = delta) and reach a granted newcomer byte for byte, base first
//!   (prefetch) and its J delta, then READY and the next round start make it done; its set stream from J is the
//!   spectator lane's resume, unchanged;
//! - an asked newcomer gets nothing before the host's yes; a refusal ends it; a player returning to its own seat is not
//!   asked;
//! - refusals (too large, corrupted, wrong identity, wrong game, bad header, no base, no session, out of order, memory
//!   full, stall) are a STATUS to the uploader and the room goes on (the members' streams are those of a run without
//!   any seed traffic);
//! - a newcomer slower than the cap (or a round start first) is MISSED and moves to the next J; three misses FAILED;
//! - the host leaving or the match ending mid-transfer ends every transfer cleanly and frees the store;
//! - a plain spectator (a 3.5 client's ticket) never sees SEED in its WELCOME nor a SPEC_SEED record; with `--seed off`
//!   no role exists and SPEC_SEED is the protocol error it was.

use sha2::{Digest, Sha256};

use blt2_net::fuzzing_spect::{spect_addr, SpectNet, PROBE_WATCH8};
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::crypto::Ticket;
use blt2_net::relay::{RelayConfig, RelayEvent};
use blt2_net::seed_wire::*;
use blt2_net::spect_client::{SpectClient, SpectClientConfig, SpectClientState};
use blt2_net::spect_wire::*;

const HOST: u8 = 0;
const NEW: u8 = 1;
const OBS: u8 = 2;

fn rc(seed: bool) -> RelayConfig {
    let mut c = RelayConfig::dedicated();
    c.spectate = true;
    c.rejoin = true;
    c.takeover = true;
    c.seed = seed;
    c
}

fn probe(seed: u64, secs: f64, kill: Option<(u8, f64)>) -> ProbeConfig {
    ProbeConfig {
        stations: 3,
        lobby_secs: 2.0,
        run_secs: secs,
        seed,
        kill_slot: kill.map(|k| k.0),
        kill_secs: kill.map_or(0.0, |k| k.1),
        ..Default::default()
    }
}

fn ticket(i: u8) -> Ticket {
    Ticket::dev(b"durum-role seed test", "SEED", i)
}

/// A spectator-lane client of index `i` (`req` None = the uploader: no SPEC_REQ).
fn client(net: &mut SpectNet, i: u8, gen: u16, req: Option<SpecReq>) {
    let mut c = SpectClientConfig::new(
        ticket(i),
        0x7100_0000 + i as u64 * 31 + gen as u64 * 1009 + 1,
        blt2_net::util::unix_ms() + i as u64 + gen as u64 * 10,
        PROBE_WATCH8,
        [0; 20],
    );
    match req {
        Some(q) => c.req = q,
        None => c.no_req = true,
    }
    let idx = i as usize;
    while net.specs.len() <= idx {
        net.specs.push(None);
        net.spec_addrs.push(spect_addr(net.spec_addrs.len(), 0));
        net.spec_blocked.push(false);
    }
    net.spec_addrs[idx] = spect_addr(idx, gen);
    net.specs[idx] = Some(SpectClient::new(c));
}

fn next_session() -> SpecReq {
    SpecReq { flags: req_flags::NEXT_SESSION, codecs: 1, resume_epoch: 0, resume_n: 0 }
}

/// A net whose match runs, with the parent's uploader (index 0) bound.
fn net_with_host(seed: u64, secs: f64, kill: Option<(u8, f64)>, on: bool) -> SpectNet {
    let mut net = SpectNet::new(&probe(seed, secs, kill), rc(on), true);
    net.run_secs(3.0);
    assert!(net.relay.seed_ds_epoch(net.room).is_some(), "the match runs");
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, HOST, ticket(HOST)));
    assert_eq!(net.relay.seed_role(now, net.room, HOST, seed_role::HOST), on);
    client(&mut net, HOST, 0, None);
    net.run_secs(0.3);
    assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
    net
}

/// A newcomer of index `i` (take ticket) with role `r`.
fn newcomer(net: &mut SpectNet, i: u8, gen: u16, r: u8) {
    let now = net.now;
    assert!(net.relay.add_rejoiner(now, net.room, i, ticket(i), TAKE_AID));
    assert!(net.relay.seed_role(now, net.room, i, r));
    client(net, i, gen, Some(next_session()));
    net.run_secs(0.3);
    assert_eq!(net.spec(i as usize).state, SpectClientState::Established);
}

/// A B2DZ v1 container of `size` bytes (the room's ROM: all-zero SHA-1).
fn boxc(kind: u8, pt: u8, key: (u32, u32), base: (u32, u32), size: usize, fill: u8) -> Vec<u8> {
    let game = "0".repeat(40);
    let mut b = vec![0u8; 112];
    b[..4].copy_from_slice(b"B2DZ");
    b[4..6].copy_from_slice(&1u16.to_le_bytes());
    b[6..8].copy_from_slice(&((112 + 8 + 40) as u16).to_le_bytes());
    b[8] = kind;
    b[9] = pt;
    b[12..16].copy_from_slice(&key.0.to_le_bytes());
    b[16..20].copy_from_slice(&key.1.to_le_bytes());
    b[56..60].copy_from_slice(&base.0.to_le_bytes());
    b[60..64].copy_from_slice(&base.1.to_le_bytes());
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
    let t = size as u32;
    b[108..112].copy_from_slice(&t.to_le_bytes());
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

/// Send OPEN, DATA, END from client `i` (as fast as its R window allows), then wait for the relay's STATUS of `xfer`.
fn send_box(net: &mut SpectNet, i: u8, open: &SeedOpen, data: &[u8]) -> u8 {
    let mut recs = vec![SeedRec::Open(open.clone())];
    for (k, c) in data.chunks(SEED_DATA_MAX).enumerate() {
        recs.push(SeedRec::Data { xfer: open.xfer, offset: (k * SEED_DATA_MAX) as u32, data: c.to_vec() });
    }
    recs.push(SeedRec::End { xfer: open.xfer, size: data.len() as u32 });
    send_recs(net, i, &recs, Some(open.xfer))
}

fn send_recs(net: &mut SpectNet, i: u8, recs: &[SeedRec], wait_xfer: Option<u32>) -> u8 {
    let mut k = 0;
    let t_end = net.now + 30_000_000;
    while net.now < t_end {
        while k < recs.len() && net.spec(i as usize).send_seed(&recs[k]) {
            k += 1;
        }
        net.run_secs(0.002);
        if k == recs.len() {
            let Some(x) = wait_xfer else { return 0 };
            let got = net.spec(i as usize).seeds.iter().rev().find_map(|r| match r {
                SeedRec::Status { code, xfer, .. } if *xfer == x => Some(*code),
                _ => None,
            });
            if let Some(c) = got {
                return c;
            }
        }
    }
    panic!("no STATUS for xfer {:?} ({} of {} records sent)", wait_xfer, k, recs.len());
}

/// The complete containers a client received (OPEN..END, checked), and its STATUS codes, in order.
fn received(c: &SpectClient) -> (Vec<(SeedOpen, Vec<u8>)>, Vec<u8>) {
    let mut out = Vec::new();
    let mut st = Vec::new();
    let mut cur: Option<(SeedOpen, Vec<u8>)> = None;
    for r in &c.seeds {
        match r {
            SeedRec::Open(o) => cur = Some((o.clone(), Vec::new())),
            SeedRec::Data { xfer, offset, data } => {
                let (o, b) = cur.as_mut().expect("DATA after OPEN");
                assert_eq!(*xfer, o.xfer);
                assert_eq!(*offset as usize, b.len(), "in order");
                b.extend_from_slice(data);
            }
            SeedRec::End { xfer, size } => {
                let (o, b) = cur.take().expect("END after OPEN");
                assert_eq!((*xfer, *size as usize), (o.xfer, b.len()));
                assert_eq!(<[u8; 32]>::from(Sha256::digest(&b)), o.sha256, "sha256");
                out.push((o, b));
            }
            SeedRec::Status { code, .. } => st.push(*code),
            SeedRec::Ready { .. } => panic!("READY from the relay"),
        }
    }
    (out, st)
}

fn send_ready(net: &mut SpectNet, i: u8, key: (u32, u32)) {
    assert!(net.spec(i as usize).send_seed(&SeedRec::Ready { ds_epoch: key.0, n: key.1 }));
    net.run_secs(0.2);
}

fn seed_events(net: &mut SpectNet, out: &mut Vec<(u8, &'static str)>) {
    for e in net.relay.take_events() {
        if let RelayEvent::SpectState { spect, state, .. } = e {
            if state.starts_with("seed_") {
                out.push((spect, state));
            }
        }
    }
}

fn run_until_received(net: &mut SpectNet, i: u8, boxes: usize, secs: f64) {
    let t_end = net.now + (secs * 1e6) as u64;
    while net.now < t_end && received(net.spec(i as usize)).0.len() < boxes {
        net.run_secs(0.05);
    }
    assert!(received(net.spec(i as usize)).0.len() >= boxes, "{} containers by now", boxes);
}

/// The whole path: stored R and J, a newcomer asked, granted, base prefetched, its J, READY, done at the round start;
/// its set stream from J on is the lane's resume. The plain spectator next to it sees nothing of it.
#[test]
fn a_granted_newcomer_gets_base_and_j_then_ready_and_done() {
    let mut net = net_with_host(21, 40.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let mut evs = Vec::new();
    // a plain spectator (a 3.5 client's ticket): WELCOME without SEED, never a SPEC_SEED record
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, OBS, ticket(OBS)));
    client(&mut net, OBS, 0, Some(SpectNet::from_start()));
    // the uploader's WELCOME carries SEED
    assert_eq!(net.spec(HOST as usize).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 300_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    assert_eq!(net.relay.seed_stored(net.room), (Some(r1), None));
    // the newcomer asks: nothing flows before the answer
    newcomer(&mut net, NEW, 0, seed_role::ASKED);
    assert_eq!(net.spec(NEW as usize).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
    net.run_secs(1.0);
    assert!(net.spec(NEW as usize).seeds.is_empty());
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("asked"));
    // yes: GRANTED, the base at once
    let now = net.now;
    assert!(net.relay.seed_answer(now, net.room, NEW, true));
    assert!(!net.relay.seed_answer(now, net.room, NEW, true), "answered once");
    run_until_received(&mut net, NEW, 1, 10.0);
    let (got, st) = received(net.spec(NEW as usize));
    assert_eq!(st, vec![status::GRANTED]);
    assert_eq!(got[0].1, base);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    // the J: its delta follows, nothing else
    let j1 = (ep, 1500);
    let delta = boxc(box_kind::DELTA, point::J, j1, r1, 70_000, 2);
    assert_eq!(send_box(&mut net, HOST, &open_of(&delta, box_kind::DELTA, point::J, j1, r1, 2), &delta), status::STORED);
    run_until_received(&mut net, NEW, 2, 5.0);
    net.run_secs(0.2);
    let (got, _) = received(net.spec(NEW as usize));
    assert_eq!(got.len(), 2);
    assert_eq!((got[1].0.key(), got[1].0.base_key(), &got[1].1), (j1, r1, &delta));
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("sent"));
    // its set stream from J on: the lane's resume, as for any spectator
    let live = net.relay.spect_live_n(net.room).unwrap();
    net.spec(NEW as usize).request(SpecReq { flags: req_flags::FROM_START, codecs: 1, resume_epoch: ep, resume_n: live.min(j1.1) });
    net.run_secs(2.0);
    let w = net.spec(NEW as usize).sessions.last().cloned().expect("a stream");
    assert!(w.set_hashes.keys().any(|n| *n as u32 > live), "sets after the J flow");
    // READY for another key: refused, nothing changes; then its own key
    send_ready(&mut net, NEW, (ep, 7));
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("sent"));
    send_ready(&mut net, NEW, j1);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("ready"));
    let (_, st) = received(net.spec(NEW as usize));
    assert_eq!(st, vec![status::GRANTED, status::READY_BAD, status::READY_OK]);
    // the next round start: done (and the new base becomes the store's)
    let r2 = (ep, 1800);
    let base2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 280_000, 3);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base2, box_kind::FULL, point::R, r2, (0, 0), 3), &base2), status::STORED);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("done"));
    assert_eq!(net.relay.seed_stored(net.room), (Some(r2), None));
    seed_events(&mut net, &mut evs);
    assert_eq!(evs, vec![(NEW, "seed_granted"), (NEW, "seed_sent"), (NEW, "seed_ready"), (NEW, "seed_done")]);
    // the plain spectator: no SEED in its WELCOME, no SPEC_SEED record, its stream without errors
    let o = net.spec(OBS as usize);
    assert_eq!(o.welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE);
    assert!(o.seeds.is_empty() && o.errors.is_empty(), "{:?}", o.errors);
    assert_eq!(net.spec(HOST as usize).seeds.iter().filter(|r| matches!(r, SeedRec::Status { code: status::STORED, .. })).count(), 3);
    let c = net.relay.seed_counters().clone();
    assert_eq!((c.stored_r, c.stored_j, c.granted, c.ready, c.done), (2, 1, 1, 1, 1));
    net.run_until(net.start_us() + 41_000_000);
    let rep = net.evaluate();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
}

/// The members' datagrams are identical with and without seed traffic (the relay's choices for the room never
/// depend on it).
#[test]
fn members_streams_do_not_see_the_seed_traffic() {
    let run = |with: bool| {
        let mut net = net_with_host(33, 12.0, None, true);
        if with {
            let ep = net.relay.seed_ds_epoch(net.room).unwrap();
            let base = boxc(box_kind::FULL, point::R, (ep, 50), (0, 0), 200_000, 9);
            send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, (ep, 50), (0, 0), 1), &base);
            newcomer(&mut net, NEW, 0, seed_role::OWN);
        }
        net.run_until(net.start_us() + 12_000_000);
        net.member_streams().to_vec()
    };
    assert_eq!(run(false), run(true));
}

/// Every refusal is a STATUS to the uploader; the room goes on and a good container afterwards is stored.
#[test]
fn bad_containers_are_refused_and_the_room_goes_on() {
    let mut net = net_with_host(41, 40.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let good = boxc(box_kind::FULL, point::R, r1, (0, 0), 120_000, 1);
    let mut x = 10;
    fn try_box(net: &mut SpectNet, x: &mut u32, o: SeedOpen, data: &[u8]) -> u8 {
        *x += 1;
        let mut o = o;
        o.xfer = *x;
        send_box(net, HOST, &o, data)
    }
    // a delta with no base yet
    let d = boxc(box_kind::DELTA, point::J, (ep, 200), r1, 9_000, 2);
    assert_eq!(try_box(&mut net, &mut x, open_of(&d, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d), status::NO_BASE);
    // over the cap of its kind: refused at OPEN, before a byte is buffered
    let mut o = open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 0);
    o.size = (SEED_FULL_MAX + 1) as u32;
    x += 1;
    o.xfer = x;
    assert_eq!(send_recs(&mut net, HOST, &[SeedRec::Open(o)], Some(x)), status::TOO_LARGE);
    assert_eq!(net.relay.seed_bytes(None), 0);
    // corrupted on the way (sha256)
    let mut bad = good.clone();
    bad[5000] ^= 0x40;
    assert_eq!(try_box(&mut net, &mut x, open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &bad), status::BAD_SHA);
    // another room's identity (watch8)
    let mut o = open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 0);
    o.watch8 = *b"OTHER\0\0\0";
    assert_eq!(try_box(&mut net, &mut x, o, &good), status::IDENTITY);
    // another game (the container's game SHA-1 is not the room's ROM)
    let mut g = good.clone();
    g[120] = b'1';
    assert_eq!(try_box(&mut net, &mut x, open_of(&g, box_kind::FULL, point::R, r1, (0, 0), 0), &g), status::IDENTITY);
    // the container's header disagrees with OPEN (its key)
    let h = boxc(box_kind::FULL, point::R, (ep, 101), (0, 0), 120_000, 1);
    assert_eq!(try_box(&mut net, &mut x, open_of(&h, box_kind::FULL, point::R, r1, (0, 0), 0), &h), status::HEADER);
    // not a container at all
    let mut z = good.clone();
    z[0] = b'X';
    assert_eq!(try_box(&mut net, &mut x, open_of(&z, box_kind::FULL, point::R, r1, (0, 0), 0), &z), status::HEADER);
    // another DataSharing session
    assert_eq!(try_box(&mut net, &mut x, open_of(&good, box_kind::FULL, point::R, (ep + 1, 100), (0, 0), 0), &good), status::NO_SESSION);
    // DATA out of order
    x += 1;
    let o = open_of(&good, box_kind::FULL, point::R, r1, (0, 0), x);
    let recs = vec![SeedRec::Open(o), SeedRec::Data { xfer: x, offset: 7, data: good[7..100].to_vec() }];
    assert_eq!(send_recs(&mut net, HOST, &recs, Some(x)), status::BAD_DATA);
    // the room's memory cap
    net.relay.seed_caps(100_000, 0);
    assert_eq!(try_box(&mut net, &mut x, open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &good), status::FULL);
    net.relay.seed_caps(0, 0);
    assert_eq!(net.relay.seed_bytes(None), 0, "nothing held after the refusals");
    // a stalled upload: TIMEOUT after the idle limit
    x += 1;
    let o = open_of(&good, box_kind::FULL, point::R, r1, (0, 0), x);
    send_recs(&mut net, HOST, &[SeedRec::Open(o), SeedRec::Data { xfer: x, offset: 0, data: good[..1000].to_vec() }], None);
    net.run_secs(SEED_UPLOAD_IDLE_US as f64 / 1e6 + 0.5);
    assert!(net.spec(HOST as usize).seeds.iter().any(|r| matches!(r, SeedRec::Status { code: status::TIMEOUT, xfer, .. } if *xfer == x)));
    assert_eq!(net.relay.seed_bytes(None), 0);
    // the room went on: a good one is stored, the members saw nothing
    assert_eq!(try_box(&mut net, &mut x, open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 0), &good), status::STORED);
    assert_eq!(net.relay.seed_stored(net.room).0, Some(r1));
    assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
    // a delta of the right base key but against another capture of it (its base SHA-256 is not the stored base's)
    let mut d2 = boxc(box_kind::DELTA, point::J, (ep, 200), r1, 9_000, 2);
    d2[64] ^= 1;
    assert_eq!(try_box(&mut net, &mut x, open_of(&d2, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d2), status::NO_BASE);
    assert_eq!(try_box(&mut net, &mut x, open_of(&d, box_kind::DELTA, point::J, (ep, 200), r1, 0), &d), status::STORED);
    net.run_until((net.start_us() + 41_000_000).max(net.now + 1_000_000));
    let rep = net.evaluate();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
    // the newcomer side may not upload, the uploader may not send READY: the protocol error of the lane
    newcomer(&mut net, NEW, 0, seed_role::OWN);
    let before = net.relay.spect_counters().drop_protocol;
    send_recs(&mut net, NEW, &[SeedRec::Open(open_of(&good, box_kind::FULL, point::R, r1, (0, 0), 1))], None);
    net.run_secs(0.2);
    assert_eq!(net.relay.spect_counters().drop_protocol, before + 1);
    assert!(matches!(net.spec(NEW as usize).state, SpectClientState::Closed(_)));
}

/// A newcomer slower than the cap is MISSED and tries the next J; a round start before its READY is a miss too;
/// SEED_MISSES_MAX misses end it (FAILED).
#[test]
fn a_slow_newcomer_moves_to_the_next_round() {
    let mut net = net_with_host(52, 200.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 60_000, 1);
    send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base);
    newcomer(&mut net, NEW, 0, seed_role::OWN);
    let j1 = (ep, 900);
    let d1 = boxc(box_kind::DELTA, point::J, j1, r1, 9_000, 2);
    send_box(&mut net, HOST, &open_of(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1);
    run_until_received(&mut net, NEW, 2, 5.0);
    // past the one-minute cap without READY: MISSED, waiting for the next J
    net.run_secs(SYNC_CAP_US as f64 / 1e6 + 1.0);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    assert_eq!(received(net.spec(NEW as usize)).1.last(), Some(&status::MISSED));
    // a READY for the missed J is not taken any more
    send_ready(&mut net, NEW, j1);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    // the next round: R, J; it gets the new base and J, and is READY in time: done at the following R
    let r2 = (ep, 1000);
    let b2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 60_000, 3);
    send_box(&mut net, HOST, &open_of(&b2, box_kind::FULL, point::R, r2, (0, 0), 3), &b2);
    let j2 = (ep, 1900);
    let d2 = boxc(box_kind::DELTA, point::J, j2, r2, 9_000, 4);
    send_box(&mut net, HOST, &open_of(&d2, box_kind::DELTA, point::J, j2, r2, 4), &d2);
    run_until_received(&mut net, NEW, 4, 5.0);
    let (got, _) = received(net.spec(NEW as usize));
    assert_eq!((got[2].0.key(), got[3].0.key()), (r2, j2));
    // a round start before READY: a miss too
    let r3 = (ep, 2000);
    let b3 = boxc(box_kind::FULL, point::R, r3, (0, 0), 60_000, 5);
    send_box(&mut net, HOST, &open_of(&b3, box_kind::FULL, point::R, r3, (0, 0), 5), &b3);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    // the third miss: FAILED, nothing more is sent
    let j3 = (ep, 2900);
    let d3 = boxc(box_kind::DELTA, point::J, j3, r3, 9_000, 6);
    send_box(&mut net, HOST, &open_of(&d3, box_kind::DELTA, point::J, j3, r3, 6), &d3);
    let r4 = (ep, 3000);
    let b4 = boxc(box_kind::FULL, point::R, r4, (0, 0), 60_000, 7);
    send_box(&mut net, HOST, &open_of(&b4, box_kind::FULL, point::R, r4, (0, 0), 7), &b4);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("failed"));
    let n = received(net.spec(NEW as usize)).0.len();
    let j4 = (ep, 3900);
    let d4 = boxc(box_kind::DELTA, point::J, j4, r4, 9_000, 8);
    send_box(&mut net, HOST, &open_of(&d4, box_kind::DELTA, point::J, j4, r4, 8), &d4);
    net.run_secs(2.0);
    assert_eq!(received(net.spec(NEW as usize)).0.len(), n, "nothing after FAILED");
    assert_eq!(received(net.spec(NEW as usize)).1.last(), Some(&status::FAILED));
    let c = net.relay.seed_counters();
    assert_eq!((c.missed, c.failed), (3, 1));
}

/// The asked newcomer: a no ends it; one granted during the Results gets the J stored now (within the cap).
#[test]
fn the_host_answers_and_an_own_seat_return_is_not_asked() {
    let mut net = net_with_host(61, 40.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 50_000, 1);
    send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base);
    let j1 = (ep, 900);
    let d1 = boxc(box_kind::DELTA, point::J, j1, r1, 9_000, 2);
    send_box(&mut net, HOST, &open_of(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1);
    // no
    newcomer(&mut net, NEW, 0, seed_role::ASKED);
    let now = net.now;
    assert!(net.relay.seed_answer(now, net.room, NEW, false));
    net.run_secs(0.5);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("refused"));
    let (got, st) = received(net.spec(NEW as usize));
    assert!(got.is_empty());
    assert_eq!(st, vec![status::REFUSED]);
    // a returning player: granted at once, and the J of these Results is its target (base + delta)
    newcomer(&mut net, 3, 0, seed_role::OWN);
    run_until_received(&mut net, 3, 2, 5.0);
    let (got, st) = received(net.spec(3));
    assert_eq!(st[0], status::GRANTED);
    assert_eq!((got[0].0.key(), got[1].0.key()), (r1, j1));
    // the newcomer leaves (its ticket goes): forgotten
    let now = net.now;
    net.relay.remove_spectator(now, net.room, 3);
    assert_eq!(net.relay.seed_joiner(net.room, 3), None);
}

/// The host leaves mid-transfer (host statue): the transfer stops with HOST_GONE, the store is freed.
#[test]
fn host_leaving_mid_transfer_ends_it_cleanly() {
    let mut net = net_with_host(71, 60.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 1_400_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    newcomer(&mut net, NEW, 0, seed_role::OWN);
    // 1.4 MB at the paced rate take about 7 s; the parent goes now, its host statue follows T_drop later
    net.cfg.kill_slot = Some(0);
    net.cfg.kill_secs = (net.now - net.start_us()) as f64 / 1e6 + 0.2;
    net.run_secs(6.5);
    let (got, st) = received(net.spec(NEW as usize));
    assert!(got.is_empty(), "the transfer did not finish");
    assert!(net.spec(NEW as usize).seeds.iter().any(|r| matches!(r, SeedRec::Data { .. })), "it had started");
    assert_eq!(st.last(), Some(&status::HOST_GONE));
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("cancelled"));
    assert_eq!(net.relay.seed_bytes(None), 0);
    assert_eq!(net.relay.seed_stored(net.room), (None, None));
}

/// 3.7 N-HOSTDONUS (H-430): once the room's host is a statue no state comes any more in the match, so nobody may wait for
/// one: a player who returns (the host itself first of all), a newcomer that asks and a watcher that register while the
/// host is away get HOST_GONE at once instead of GRANTED (a 3.6 or 3.7 app then plays from set 0). The same word reaches a
/// session that binds only after its transfer ended (registered just before the drop, or refused before it said hello).
#[test]
fn nobody_waits_for_a_state_once_the_host_is_gone() {
    let mut net = net_with_host(73, 60.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 60_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    // refused before its session is there
    let now = net.now;
    assert!(net.relay.add_rejoiner(now, net.room, 5, ticket(5), TAKE_AID));
    assert!(net.relay.seed_role(now, net.room, 5, seed_role::ASKED));
    assert!(net.relay.seed_answer(now, net.room, 5, false));
    client(&mut net, 5, 0, Some(next_session()));
    net.run_secs(0.5);
    assert_eq!(received(net.spec(5)).1, vec![status::REFUSED]);
    // granted before the drop, its session comes after the statue
    let now = net.now;
    assert!(net.relay.add_rejoiner(now, net.room, NEW, ticket(NEW), TAKE_AID));
    assert!(net.relay.seed_role(now, net.room, NEW, seed_role::OWN));
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    net.cfg.kill_slot = Some(0);
    net.cfg.kill_secs = (net.now - net.start_us()) as f64 / 1e6 + 0.2;
    net.run_secs(6.5);
    assert_eq!(net.relay.counters.hostmig.statues, 1, "the dropped host is a statue");
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("cancelled"));
    client(&mut net, NEW, 0, Some(next_session()));
    // the three kinds that register while the host is away (its uploader registration may still stand in the lobby)
    for (i, r) in [(OBS, seed_role::WATCH), (3, seed_role::OWN), (4, seed_role::ASKED)] {
        let now = net.now;
        if r == seed_role::WATCH {
            assert!(net.relay.add_spectator(now, net.room, i, ticket(i)));
        } else {
            assert!(net.relay.add_rejoiner(now, net.room, i, ticket(i), TAKE_AID));
        }
        assert!(net.relay.seed_role(now, net.room, i, r));
        assert_eq!(net.relay.seed_joiner(net.room, i), Some("cancelled"));
        client(&mut net, i, 0, Some(next_session()));
    }
    net.run_secs(0.5);
    for i in [NEW, OBS, 3, 4] {
        let c = net.spec(i as usize);
        assert_eq!(c.welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
        let (got, st) = received(c);
        assert!(got.is_empty());
        assert_eq!(st, vec![status::HOST_GONE], "newcomer {i}");
        assert!(net.spec(i as usize).errors.is_empty());
    }
    let now = net.now;
    assert!(!net.relay.seed_answer(now, net.room, 4, true), "nothing to answer any more");
    assert_eq!(net.relay.seed_bytes(None), 0);
}

/// 3.7 N-CILA (N-HOSTDONUS KI-2): the host still plays, but its uploader's registration is gone (the lobby line was down for 30 s).
/// Whoever waits for a state or for the host's answer hears HOST_GONE after [`SEED_UP_GONE_US`] instead of waiting until the match
/// ends; an uploader that is back before that serves them as if nothing had happened.
#[test]
fn nobody_waits_without_end_for_an_uploader_that_is_gone() {
    let mut net = net_with_host(75, 200.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 60_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    newcomer(&mut net, NEW, 0, seed_role::OWN);
    let grace = SEED_UP_GONE_US as f64 / 1e6;
    // gone, and registered again 3 s before the end of the grace: NEW still waits, and gets the next J from the new uploader
    let now = net.now;
    net.relay.remove_spectator(now, net.room, HOST);
    net.run_secs(grace - 3.0);
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, HOST, ticket(HOST)));
    assert!(net.relay.seed_role(now, net.room, HOST, seed_role::HOST));
    client(&mut net, HOST, 1, None);
    net.run_secs(grace + 5.0);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    let j1 = (ep, 900);
    let d1 = boxc(box_kind::DELTA, point::J, j1, r1, 9_000, 2);
    assert_eq!(send_box(&mut net, HOST, &open_of(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1), status::STORED);
    net.run_secs(2.0);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("sent"));
    send_ready(&mut net, NEW, j1);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("ready"));
    // gone for good: the one that waits for the host's answer and the one that waits for a J end; a READY one is left alone
    newcomer(&mut net, OBS, 0, seed_role::ASKED);
    newcomer(&mut net, 3, 0, seed_role::ASKED);
    let now = net.now;
    assert!(net.relay.seed_answer(now, net.room, 3, true));
    // (its J is the one stored now: it misses it first, then waits)
    net.relay.remove_spectator(now, net.room, HOST);
    net.run_secs(grace - 1.0);
    assert_eq!(net.relay.seed_joiner(net.room, OBS), Some("asked"));
    net.run_secs(2.0);
    assert_eq!(net.relay.seed_joiner(net.room, OBS), Some("cancelled"));
    assert_eq!(received(net.spec(OBS as usize)).1, vec![status::HOST_GONE]);
    net.run_secs(SYNC_CAP_US as f64 / 1e6);
    assert_eq!(net.relay.seed_joiner(net.room, 3), Some("cancelled"));
    assert_eq!(received(net.spec(3)).1.last(), Some(&status::HOST_GONE));
    assert_eq!(net.relay.seed_counters().missed, 1, "it had its minute first");
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("ready"));
    assert!(net.relay.seed_ds_epoch(net.room).is_some(), "the match goes on");
}

/// The match ends mid-transfer (the relay room closes): MATCH_END, everything freed.
#[test]
fn match_end_mid_transfer_ends_it_cleanly() {
    let mut net = net_with_host(81, 40.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 1_400_000, 1);
    send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base);
    newcomer(&mut net, NEW, 0, seed_role::OWN);
    net.run_secs(2.0);
    // an upload in flight too
    let b2 = boxc(box_kind::FULL, point::R, (ep, 200), (0, 0), 1_400_000, 2);
    let o = open_of(&b2, box_kind::FULL, point::R, (ep, 200), (0, 0), 9);
    send_recs(&mut net, HOST, &[SeedRec::Open(o), SeedRec::Data { xfer: 9, offset: 0, data: b2[..1000].to_vec() }], None);
    net.run_secs(0.1);
    let st: Vec<SeedRec> = net.spec(HOST as usize).seeds.iter().filter(|r| matches!(r, SeedRec::Status { .. })).cloned().collect();
    assert!(net.relay.seed_bytes(None) > base.len(), "{} {:?} {:?}", net.relay.seed_bytes(None), net.relay.seed_counters(), st);
    let now = net.now;
    net.relay.close_room(now, net.room);
    net.run_secs(1.0);
    let (got, st) = received(net.spec(NEW as usize));
    assert!(got.is_empty());
    assert_eq!(st.last(), Some(&status::MATCH_END));
    assert!(net.spec(HOST as usize).seeds.iter().any(|r| matches!(r, SeedRec::Status { code: status::MATCH_END, xfer: 9, .. })));
    assert_eq!(net.relay.seed_bytes(None), 0);
}

/// `--seed off`: no role can be set, a seed record is the protocol error it was, WELCOMEs are SPECTATE only.
#[test]
fn seed_off_is_the_relay_before_it() {
    let mut net = net_with_host(91, 20.0, None, false);
    assert_eq!(net.spec(HOST as usize).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let base = boxc(box_kind::FULL, point::R, (ep, 1), (0, 0), 50_000, 1);
    let before = net.relay.spect_counters().drop_protocol;
    send_recs(&mut net, HOST, &[SeedRec::Open(open_of(&base, box_kind::FULL, point::R, (ep, 1), (0, 0), 1))], None);
    net.run_secs(0.2);
    assert_eq!(net.relay.spect_counters().drop_protocol, before + 1);
    assert_eq!(net.relay.seed_bytes(None), 0);
    let now = net.now;
    assert!(net.relay.add_rejoiner(now, net.room, NEW, ticket(NEW), TAKE_AID));
    assert!(!net.relay.seed_role(now, net.room, NEW, seed_role::ASKED));
    assert_eq!(net.relay.seed_counters(), &Default::default());
}

/// A seed role on the wrong kind of ticket is refused: the uploader on a plain spectator ticket only, a newcomer's on a
/// take / return ticket only.
#[test]
fn roles_need_their_kind_of_ticket() {
    let mut net = net_with_host(95, 10.0, None, true);
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, OBS, ticket(OBS)));
    assert!(!net.relay.seed_role(now, net.room, OBS, seed_role::ASKED));
    assert!(net.relay.add_rejoiner(now, net.room, NEW, ticket(NEW), TAKE_AID));
    assert!(!net.relay.seed_role(now, net.room, NEW, seed_role::HOST));
    assert!(!net.relay.seed_role(now, net.room, 5, seed_role::OWN), "no ticket");
    // DURUM-YOLLAR: a watcher on a plain spectator ticket only
    assert!(!net.relay.seed_role(now, net.room, NEW, seed_role::WATCH), "a watcher's role on a take ticket");
    assert!(!net.relay.seed_role(now, net.room, OBS, seed_role::WATCH + 1), "no such role");
}

/// DURUM-YOLLAR: a spectator that watches from the next round (WATCH, a plain spectator ticket) is granted without a
/// question, gets the base and the J like a newcomer, READY then the round start: done.
#[test]
fn a_watcher_is_granted_without_a_question() {
    let mut net = net_with_host(97, 30.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 200_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, OBS, ticket(OBS)));
    assert!(net.relay.seed_role(now, net.room, OBS, seed_role::WATCH));
    client(&mut net, OBS, 0, Some(next_session()));
    net.run_secs(0.3);
    assert_eq!(net.spec(OBS as usize).welcome.as_ref().unwrap().server_flags, SERVER_FLAG_SPECTATE | SERVER_FLAG_SEED);
    run_until_received(&mut net, OBS, 1, 10.0);
    let (got, st) = received(net.spec(OBS as usize));
    assert_eq!(st, vec![status::GRANTED]);
    assert_eq!(got[0].1, base);
    let j1 = (ep, 900);
    let delta = boxc(box_kind::DELTA, point::J, j1, r1, 50_000, 2);
    assert_eq!(send_box(&mut net, HOST, &open_of(&delta, box_kind::DELTA, point::J, j1, r1, 2), &delta), status::STORED);
    run_until_received(&mut net, OBS, 2, 5.0);
    send_ready(&mut net, OBS, j1);
    assert_eq!(net.relay.seed_joiner(net.room, OBS), Some("ready"));
    let r2 = (ep, 1200);
    let base2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 200_000, 3);
    assert_eq!(send_box(&mut net, HOST, &open_of(&base2, box_kind::FULL, point::R, r2, (0, 0), 3), &base2), status::STORED);
    assert_eq!(net.relay.seed_joiner(net.room, OBS), Some("done"));
    let c = net.relay.seed_counters().clone();
    assert_eq!((c.granted, c.ready, c.done, c.answered_no), (1, 1, 1, 0));
}

/// The points the relay handed to the writer (room, key, full?), and whether a stream end without capture came.
fn points_out(net: &mut SpectNet) -> (Vec<(u32, (u32, u32), u8)>, usize) {
    let mut v = Vec::new();
    let mut aborts = 0;
    for m in net.relay.take_replay_points() {
        match m {
            blt2_net::replay_store::PointMsg::Point { room, point } => {
                v.push((room, (point.ds_epoch, point.n), point.data[8]));
            }
            blt2_net::replay_store::PointMsg::Abort { .. } => aborts += 1,
        }
    }
    (v, aborts)
}

/// 3.6 DURUM-TEKRAR / G-SUNUCU-NOKTA (ruling 291): with `--replays on --replay-points on` the first round start goes to
/// the writer in full at once; a later one waits for the host's replay point (P: the same round start as a delta
/// against the previous point), which goes instead; a round start whose replay point never comes is written in full
/// (at the next round start or at the capture). The capture names the room's stream; J never becomes a point. With the
/// switch off nothing flows, a replay point is refused, and the capture is otherwise the same.
#[test]
fn round_points_ride_the_replay_capture_only_when_switched_on() {
    let run = |points: bool| {
        let mut net = net_with_host(57, 30.0, None, true);
        net.relay.replays_enable(true);
        net.relay.replay_points_enable(points);
        assert_eq!(net.relay.replay_points_on(), points);
        let ep = net.relay.seed_ds_epoch(net.room).unwrap();
        let room = net.room;
        let r1 = (ep, 100);
        let base = boxc(box_kind::FULL, point::R, r1, (0, 0), 200_000, 1);
        assert_eq!(send_box(&mut net, HOST, &open_of(&base, box_kind::FULL, point::R, r1, (0, 0), 1), &base), status::STORED);
        let j1 = (ep, 600);
        let delta = boxc(box_kind::DELTA, point::J, j1, r1, 20_000, 2);
        assert_eq!(send_box(&mut net, HOST, &open_of(&delta, box_kind::DELTA, point::J, j1, r1, 2), &delta), status::STORED);
        let r2 = (ep, 900);
        let base2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 180_000, 3);
        assert_eq!(send_box(&mut net, HOST, &open_of(&base2, box_kind::FULL, point::R, r2, (0, 0), 3), &base2), status::STORED);
        // the host's replay point of r2 (a round-start container: header R, kind delta, base r1)
        let p2 = boxc(box_kind::DELTA, point::R, r2, r1, 15_000, 4);
        let st = send_box(&mut net, HOST, &open_of(&p2, box_kind::DELTA, point::P, r2, r1, 4), &p2);
        assert_eq!(st, if points { status::STORED } else { status::NO_SESSION });
        // r3 comes without its replay point: written in full at the capture
        let r3 = (ep, 1500);
        let base3 = boxc(box_kind::FULL, point::R, r3, (0, 0), 170_000, 5);
        assert_eq!(send_box(&mut net, HOST, &open_of(&base3, box_kind::FULL, point::R, r3, (0, 0), 5), &base3), status::STORED);
        assert_eq!(net.relay.seed_stored(room).0, Some(r3), "a replay point never becomes the newcomers' base");
        let (mid, _) = points_out(&mut net);
        let now = net.now;
        net.relay.close_room(now, room);
        net.run_secs(0.5);
        let (end, aborts) = points_out(&mut net);
        let caps = net.relay.take_replay_captures();
        assert_eq!(caps.len(), 1, "the session is captured");
        assert_eq!(aborts, 0);
        assert_eq!(net.relay.replay_points_counts().2, 0, "the room's stream left with it");
        let mut all = mid;
        all.extend(end);
        (caps.into_iter().next().unwrap(), all, room, (r1, r2, r3), net.relay.seed_counters().stored_p)
    };
    let (on, pts, room, (r1, r2, r3), stored_p) = run(true);
    assert_eq!(pts, vec![(room, r1, box_kind::FULL), (room, r2, box_kind::DELTA), (room, r3, box_kind::FULL)]);
    assert_eq!(on.points_room, Some(room));
    assert_eq!(stored_p, 1);
    let (off, pts_off, _, _, _) = run(false);
    assert!(pts_off.is_empty());
    assert_eq!(off.points_room, None);
    assert_eq!(format!("{:?}", on.records), format!("{:?}", off.records), "the capture's records do not depend on the switch");
}

/// G-SUNUCU-NOKTA: the replay point's checks (its base must be the stream's newest point, the header a round start)
/// and the full-every policy: at most FULL_EVERY - 1 deltas follow a full point.
#[test]
fn replay_points_need_the_newest_point_as_base_and_a_full_one_comes_every_eighth() {
    let mut net = net_with_host(58, 120.0, None, true);
    net.relay.replays_enable(true);
    net.relay.replay_points_enable(true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let mut xfer = 10;
    let mut prev: Option<(u32, u32)> = None;
    let mut want = Vec::new();
    for k in 0..20u32 {
        let r = (ep, 100 + 300 * k);
        let full = boxc(box_kind::FULL, point::R, r, (0, 0), 60_000, k as u8);
        xfer += 1;
        assert_eq!(send_box(&mut net, HOST, &open_of(&full, box_kind::FULL, point::R, r, (0, 0), xfer), &full), status::STORED);
        if let Some(b) = prev {
            if k == 5 {
                // a replay point against an older point, and a J container under P: refused, the round start stays full
                let old = (ep, 100);
                let bad = boxc(box_kind::DELTA, point::R, r, old, 9_000, 9);
                xfer += 1;
                assert_eq!(send_box(&mut net, HOST, &open_of(&bad, box_kind::DELTA, point::P, r, old, xfer), &bad), status::NO_BASE);
                let j = boxc(box_kind::DELTA, point::J, r, b, 9_000, 9);
                xfer += 1;
                assert_eq!(send_box(&mut net, HOST, &open_of(&j, box_kind::DELTA, point::P, r, b, xfer), &j), status::HEADER);
            } else {
                let d = boxc(box_kind::DELTA, point::R, r, b, 9_000, k as u8 + 100);
                xfer += 1;
                assert_eq!(send_box(&mut net, HOST, &open_of(&d, box_kind::DELTA, point::P, r, b, xfer), &d), status::STORED);
            }
        }
        prev = Some(r);
        want.push(r);
    }
    let (pts, _) = points_out(&mut net);
    assert_eq!(pts.len(), 20, "a point for every round start");
    assert_eq!(net.relay.replay_points_counts().3, 0, "no round start waits");
    let keys: Vec<(u32, u32)> = pts.iter().map(|p| p.1).collect();
    assert_eq!(keys, want);
    let mut since = 0;
    for (i, (_, _, kind)) in pts.iter().enumerate() {
        if *kind == box_kind::FULL {
            since = 0;
        } else {
            since += 1;
            assert!(since < blt2_net::replay_points::FULL_EVERY, "point {i}: {since} deltas in a row");
        }
    }
    // 0 full; 1..=4 deltas; 5 full (its replay point refused) and the full-every rule
    let kinds: Vec<u8> = pts.iter().map(|p| p.2).collect();
    assert_eq!(kinds[0], box_kind::FULL);
    assert_eq!(kinds[5], box_kind::FULL, "the round start whose replay point was refused");
    assert_eq!(kinds[13], box_kind::FULL, "the eighth after a full one");
    assert_eq!(kinds.iter().filter(|k| **k == box_kind::FULL).count(), 3);
    // the switch going off ends the stream without a capture
    net.relay.replay_points_enable(false);
    let (_, aborts) = points_out(&mut net);
    assert_eq!(aborts, 1);
}

/// 3.7 R-TEKRAR (H-376, P20-P1): after one R a host streams replay points (P) with growing keys, each against the one
/// before. Before 3.7 every forward one was kept (a point per P, up to MATCH_MAX = 100 MiB per match, evicting older
/// replays from the store). Now a P is taken only for the round start that waits for it (its R stored first, same key):
/// the stream holds the R alone, every P is NO_BASE (the status a 3.6 app already counts as a refused replay point).
/// A P with another key than the waiting R, and a second P for an R already taken, are refused the same way; the honest
/// P of the waiting R is still kept.
#[test]
fn replay_points_without_their_round_start_are_refused() {
    let mut net = net_with_host(59, 200.0, None, true);
    net.relay.replays_enable(true);
    net.relay.replay_points_enable(true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let room = net.room;
    let r1 = (ep, 100);
    let full = boxc(box_kind::FULL, point::R, r1, (0, 0), 30_000, 1);
    assert_eq!(send_box(&mut net, HOST, &open_of(&full, box_kind::FULL, point::R, r1, (0, 0), 1), &full), status::STORED);
    // the P20-P1 stream: 300 P, keys going forward, each against the newest point the host believes in
    let mut base = r1;
    let mut xfer = 1;
    for k in 0..300u32 {
        let key = (ep, 200 + 100 * k);
        let p = boxc(box_kind::DELTA, point::R, key, base, 2_000, k as u8);
        xfer += 1;
        assert_eq!(send_box(&mut net, HOST, &open_of(&p, box_kind::DELTA, point::P, key, base, xfer), &p), status::NO_BASE, "P {k}");
        base = key;
    }
    let (pts, _) = points_out(&mut net);
    assert_eq!(pts, vec![(room, r1, box_kind::FULL)], "the stream holds the round start alone");
    assert_eq!(net.relay.seed_counters().stored_p, 0);
    // a round start waits: a P of another key is refused, its own is kept, a second one for it is refused
    let r2 = (ep, 40_000);
    let full2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 30_000, 2);
    xfer += 1;
    assert_eq!(send_box(&mut net, HOST, &open_of(&full2, box_kind::FULL, point::R, r2, (0, 0), xfer), &full2), status::STORED);
    let wrong = (ep, 40_001);
    let pw = boxc(box_kind::DELTA, point::R, wrong, r1, 2_000, 3);
    xfer += 1;
    assert_eq!(send_box(&mut net, HOST, &open_of(&pw, box_kind::DELTA, point::P, wrong, r1, xfer), &pw), status::NO_BASE);
    let p2 = boxc(box_kind::DELTA, point::R, r2, r1, 2_000, 4);
    xfer += 1;
    assert_eq!(send_box(&mut net, HOST, &open_of(&p2, box_kind::DELTA, point::P, r2, r1, xfer), &p2), status::STORED);
    xfer += 1;
    assert_eq!(send_box(&mut net, HOST, &open_of(&p2, box_kind::DELTA, point::P, r2, r1, xfer), &p2), status::NO_BASE, "taken once");
    let (pts, _) = points_out(&mut net);
    assert_eq!(pts, vec![(room, r2, box_kind::DELTA)]);
    assert_eq!(net.relay.seed_counters().stored_p, 1);
    let (sent, dropped, _, waiting) = net.relay.replay_points_counts();
    assert_eq!((sent, dropped, waiting), (2, 0, 0), "every refused P stopped at its OPEN, before the stream");
}

/// 3.7 R-TEKRAR (H-376): an honest 8-player match (R at every round start, then its P) keeps every round point as before:
/// the first full, then deltas with a full one every FULL_EVERY, keys = the round starts, nothing refused.
#[test]
fn an_honest_eight_player_match_keeps_every_round_point() {
    let mut net = SpectNet::new(&ProbeConfig { stations: 8, ..probe(61, 300.0, None) }, rc(true), true);
    net.run_secs(3.0);
    assert!(net.relay.seed_ds_epoch(net.room).is_some(), "the match runs");
    let now = net.now;
    assert!(net.relay.add_spectator(now, net.room, HOST, ticket(HOST)));
    assert!(net.relay.seed_role(now, net.room, HOST, seed_role::HOST));
    client(&mut net, HOST, 0, None);
    net.run_secs(0.3);
    assert_eq!(net.spec(HOST as usize).state, SpectClientState::Established);
    net.relay.replays_enable(true);
    net.relay.replay_points_enable(true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let room = net.room;
    let mut xfer = 0;
    let mut prev: Option<(u32, u32)> = None;
    let mut want = Vec::new();
    for k in 0..18u32 {
        let r = (ep, 100 + 2_400 * k);
        let full = boxc(box_kind::FULL, point::R, r, (0, 0), 60_000, k as u8);
        xfer += 1;
        assert_eq!(send_box(&mut net, HOST, &open_of(&full, box_kind::FULL, point::R, r, (0, 0), xfer), &full), status::STORED);
        if let Some(b) = prev {
            let d = boxc(box_kind::DELTA, point::R, r, b, 9_000, k as u8 + 100);
            xfer += 1;
            assert_eq!(send_box(&mut net, HOST, &open_of(&d, box_kind::DELTA, point::P, r, b, xfer), &d), status::STORED, "round {k}");
        }
        prev = Some(r);
        want.push(r);
    }
    let now = net.now;
    net.relay.close_room(now, room);
    net.run_secs(0.5);
    let (pts, aborts) = points_out(&mut net);
    assert_eq!(aborts, 0);
    assert_eq!(net.relay.take_replay_captures().len(), 1, "the session is captured");
    assert_eq!(pts.iter().map(|p| p.1).collect::<Vec<_>>(), want, "a point for every round start");
    let fulls: Vec<usize> = pts.iter().enumerate().filter(|(_, p)| p.2 == box_kind::FULL).map(|(i, _)| i).collect();
    assert_eq!(fulls, vec![0, 8, 16], "the first, then every FULL_EVERY");
    assert_eq!(net.relay.seed_counters().stored_p, 17);
    assert_eq!(net.relay.replay_points_counts().1, 0, "nothing dropped");
}

/// 3.7 R-DURUM (H-377, P20-RACE): a READY that crosses the relay's MISSED (sent just before the cap) is answered READY_BAD
/// behind that MISSED, with the key of the READY; the newcomer (app/durum_rules.h ready_bad_ends: stale, nothing out)
/// keeps waiting, and the same joiner is READY_OK at the next round's J and done at the round start after it. The relay is
/// the 3.6 relay (no change): this is the order of records a 3.6 or 3.7 app sees from it.
#[test]
fn a_ready_crossing_the_missed_is_ready_bad_behind_it_and_the_next_j_still_works() {
    let mut net = net_with_host(57, 200.0, None, true);
    let ep = net.relay.seed_ds_epoch(net.room).unwrap();
    let r1 = (ep, 100);
    let b1 = boxc(box_kind::FULL, point::R, r1, (0, 0), 60_000, 1);
    send_box(&mut net, HOST, &open_of(&b1, box_kind::FULL, point::R, r1, (0, 0), 1), &b1);
    newcomer(&mut net, NEW, 0, seed_role::ASKED);
    let now = net.now;
    assert!(net.relay.seed_answer(now, net.room, NEW, true));
    let j1 = (ep, 900);
    let d1 = boxc(box_kind::DELTA, point::J, j1, r1, 9_000, 2);
    send_box(&mut net, HOST, &open_of(&d1, box_kind::DELTA, point::J, j1, r1, 2), &d1);
    run_until_received(&mut net, NEW, 2, 5.0);
    // the cap passes while its READY for J1 is still on the way: MISSED first, then the READY, answered READY_BAD (J1's key)
    net.run_secs(SYNC_CAP_US as f64 / 1e6 + 0.5);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"));
    send_ready(&mut net, NEW, j1);
    let tail: Vec<(u8, u32, u32)> = net
        .spec(NEW as usize)
        .seeds
        .iter()
        .filter_map(|r| match r {
            SeedRec::Status { code, ds_epoch, n, .. } => Some((*code, *ds_epoch, *n)),
            _ => None,
        })
        .collect();
    assert_eq!(tail[tail.len() - 2..], [(status::MISSED, j1.0, j1.1), (status::READY_BAD, j1.0, j1.1)]);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("waiting"), "still waiting for the next J, not ended");
    // the next round: its base and J reach the same joiner, its READY for J2 is taken, done at the round start after it
    let r2 = (ep, 1000);
    let b2 = boxc(box_kind::FULL, point::R, r2, (0, 0), 60_000, 3);
    send_box(&mut net, HOST, &open_of(&b2, box_kind::FULL, point::R, r2, (0, 0), 3), &b2);
    let j2 = (ep, 1900);
    let d2 = boxc(box_kind::DELTA, point::J, j2, r2, 9_000, 4);
    send_box(&mut net, HOST, &open_of(&d2, box_kind::DELTA, point::J, j2, r2, 4), &d2);
    run_until_received(&mut net, NEW, 4, 5.0);
    send_ready(&mut net, NEW, j2);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("ready"));
    assert_eq!(received(net.spec(NEW as usize)).1.last(), Some(&status::READY_OK));
    let r3 = (ep, 2000);
    let b3 = boxc(box_kind::FULL, point::R, r3, (0, 0), 60_000, 5);
    send_box(&mut net, HOST, &open_of(&b3, box_kind::FULL, point::R, r3, (0, 0), 5), &b3);
    assert_eq!(net.relay.seed_joiner(net.room, NEW), Some("done"));
    let c = net.relay.seed_counters();
    assert_eq!((c.missed, c.ready, c.done, c.failed), (1, 1, 1, 0));
    assert!(net.spec(NEW as usize).errors.is_empty(), "{:?}", net.spec(NEW as usize).errors);
}
