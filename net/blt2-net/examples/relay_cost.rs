//! Measures the relay's CPU cost per received datagram (on_datagram + flush,
//! no syscalls) in the gate scenario on the in-memory network.
use blt2_net::impair::ImpairConfig;
use blt2_net::probe::ProbeConfig;
use blt2_net::relay::RelayConfig;
use blt2_net::simnet::SimNet;
use blt2_net::stats::Hist;
use std::time::Instant;

fn main() {
    let cfg = ProbeConfig { stations: 8, lobby_secs: 10.0, run_secs: 300.0, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.l_policy = blt2_net::relay::LPolicy::Fixed(blt2_net::dsseq::L_MAX);
    let imp = ImpairConfig::parse("delay=50,jitter=10,geloss=0.02:4,outage=20000:300").unwrap();
    let mut net = SimNet::new(&cfg, rc, &imp, &imp);
    let mut h = Hist::new();
    let mut hs = Hist::new();
    let end = net.now + 300_000_000;
    // drive manually: replicate SimNet::step but time the relay calls
    while net.now < end {
        let now = net.now;
        for i in 0..net.stations.len() {
            for d in net.stations[i].tick(now) { net.up[i].submit(now, d); }
        }
        for i in 0..net.stations.len() {
            for d in net.up[i].pop_due(now) {
                let t0 = Instant::now();
                net.relay.on_datagram(now, net.addrs[i], &d);
                net.relay.flush(now);
                let out = net.relay.take_out();
                h.add(t0.elapsed().as_nanos() as u64 / 100);
                for o in out {
                    if let Some(j) = net.addrs.iter().position(|a| *a == o.dst) { net.down[j].submit(now, o.bytes); }
                }
            }
        }
        let t0 = Instant::now();
        net.relay.poll(now);
        net.relay.flush(now);
        hs.add(t0.elapsed().as_nanos() as u64 / 100);
        for o in net.relay.take_out() {
            if let Some(j) = net.addrs.iter().position(|a| *a == o.dst) { net.down[j].submit(now, o.bytes); }
        }
        for i in 0..net.stations.len() {
            for d in net.down[i].pop_due(now) { net.stations[i].on_datagram(now, &d); }
        }
        let mut t = now + 1000;
        for (i, s) in net.stations.iter().enumerate() {
            t = t.min(s.next_wakeup(now));
            if let Some(x) = net.up[i].next_due() { t = t.min(x); }
            if let Some(x) = net.down[i].next_due() { t = t.min(x); }
        }
        net.now = t.max(now + 1);
    }
    let s = h.summary();
    println!("per-datagram relay CPU (units of 0.1 us): {:?}", s);
    println!("poll+flush CPU (units of 0.1 us): {:?}", hs.summary());
}
