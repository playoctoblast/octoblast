//! SEY-5 evidence tool: a digest of every relay output (per-station datagram
//! hashes, the relay events and event-log lines sorted, the snapshot) of five
//! deterministic 8-station matches with spectators off. Built against
//! v35/int and against a branch, equal lines show that the branch leaves the
//! players' bytes unchanged (`auto_l_ms_last` in the snapshot is wall-clock
//! time and differs run to run; compare with ` snapshot=` cut off).
//! Run: `cargo run --offline --release --example spect_off_digest`.
use blt2_net::probe::{ProbeConfig, Station};
use blt2_net::proto::crypto::Ticket;
use blt2_net::relay::{Relay, RelayConfig};
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
fn fnv(h: &mut u64, b: &[u8]) { for x in b { *h ^= *x as u64; *h = h.wrapping_mul(0x100000001b3); } }
fn run(name: &str, mut rc: RelayConfig, kill: Option<(u8, f64)>, seed: u64) {
    rc.evlog = true;
    let cfg = ProbeConfig { stations: 8, lobby_secs: 2.0, run_secs: 14.0, seed, kill_slot: kill.map(|k| k.0), kill_secs: kill.map_or(0.0, |k| k.1), ..Default::default() };
    let mut relay = Relay::new_seeded(rc.clone(), seed);
    let now0 = 1_000_000u64;
    let members: Vec<(Ticket, u8, u8)> = (0..8u8).map(|s| (Ticket::dev(b"dg", "DG", s), s, if s == 0 { 0 } else { 1 })).collect();
    let room = relay.open_room_hostmig(now0, "DG", &members, 600_000_000, true, rc.host_statue);
    let addr = |s: usize| SocketAddr::new(IpAddr::V4(Ipv4Addr::new(10, 5, 0, s as u8 + 1)), 41000);
    let mut st: Vec<Station> = (0..8u8).map(|s| Station::new(&cfg, s, Ticket::dev(b"dg", "DG", s), 0x2000 + s as u64, 1_700_000_000_000 + s as u64, now0)).collect();
    let mut q: std::collections::VecDeque<(u64, usize, bool, Vec<u8>)> = Default::default();
    let mut per = vec![0xcbf29ce484222325u64; 8];
    let mut evh = 0xcbf29ce484222325u64; let mut evs: Vec<String> = Vec::new();
    let (mut n, mut bytes) = (0u64, 0u64);
    let mut now = now0;
    while now < now0 + 15_000_000 {
        if let Some((k, ks)) = kill { if now >= now0 + (ks * 1e6) as u64 { st[k as usize].killed = true; } }
        for i in 0..8 { if st[i].killed { continue; } for d in st[i].tick(now) { q.push_back((now + 5000, i, true, d)); } }
        let mut rest = std::collections::VecDeque::new();
        while let Some(x) = q.pop_front() {
            if x.0 > now { rest.push_back(x); continue; }
            let (_, i, up, d) = x;
            if st[i].killed { continue; }
            if up { relay.on_datagram(now, addr(i), &d); } else { st[i].on_datagram(now, &d); }
        }
        q = rest;
        relay.poll(now); relay.flush(now);
        for o in relay.take_out() {
            let i = (0..8).find(|i| addr(*i) == o.dst).unwrap();
            fnv(&mut per[i], &o.bytes); n += 1; bytes += o.bytes.len() as u64;
            q.push_back((now + 5000, i, false, o.bytes));
        }
        for e in relay.take_events() { evs.push(format!("{} {:?}", now, e)); }
        let (recs, _) = relay.evlog.take();
        for r in recs { evs.push(r.line("run")); }
        now += 1000;
    }
    evs.sort(); for e in &evs { fnv(&mut evh, e.as_bytes()); } let snap = serde_json::to_string(&serde_json::to_value(&relay.snapshot()).unwrap()).unwrap();
    let mut sh = 0xcbf29ce484222325u64; fnv(&mut sh, snap.as_bytes());
    let _ = room;
    println!("{} dgrams={} bytes={} per={:x?} events={:x} snapshot={:x}", name, n, bytes, per, evh, sh);
}
fn main() {
    run("dedicated", RelayConfig::dedicated(), None, 1);
    run("dedicated-k1", RelayConfig::dedicated(), Some((5, 9.0)), 2);
    run("dedicated-hostmig", RelayConfig::dedicated(), Some((0, 6.0)), 3);
    run("lan", RelayConfig::lan(), Some((3, 8.0)), 4);
    let mut lf = RelayConfig::dedicated(); lf.late_fill = true; lf.party = true; lf.seat_map = true; lf.slow_mark = true; lf.match_summary = true;
    run("dedicated-liveflags", lf, Some((4, 7.0)), 5);
}
