//! End-to-end scenarios on the deterministic in-memory network.

use blt2_net::impair::ImpairConfig;
use blt2_net::probe::ProbeConfig;
use blt2_net::relay::{LPolicy, RelayConfig};
use blt2_net::simnet::SimNet;

fn base_cfg(secs: f64) -> ProbeConfig {
    ProbeConfig {
        stations: 8,
        lobby_secs: 5.0,
        run_secs: secs,
        seed: 3,
        ..Default::default()
    }
}

#[test]
fn clean_lan_8_stations() {
    let cfg = base_cfg(20.0);
    let mut rc = RelayConfig::lan();
    rc.strict = true;
    let none = ImpairConfig::default();
    let mut net = SimNet::new(&cfg, rc, &none, &none);
    let rep = net.run_probe(3.0);
    let snap = net.relay.snapshot();
    println!("{}", serde_json::to_string_pretty(&rep.checks).unwrap());
    println!("counters: {}", serde_json::to_string(&snap.counters).unwrap());
    for (slot, m, _) in &rep.per_station {
        println!("slot {} ticks {} stalls {} sets {} rounds_rx {} replies_rx {} L {} k {}", slot, m.ticks, m.stall_frames, m.sets_consumed, m.rounds_rx, m.replies_rx, m.l, m.k);
    }
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
    assert_eq!(rep.r_end_missing, 0);
    assert!(rep.common_sets > 500, "common sets {}", rep.common_sets);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i3_asserts, 0);
}

fn report(net: &SimNet, rep: &blt2_net::probe::ProbeReport) {
    let snap = net.relay.snapshot();
    println!("checks {}", serde_json::to_string(&rep.checks).unwrap());
    println!("counters {}", serde_json::to_string(&snap.counters).unwrap());
    println!("latency {:?}", snap.added_latency_us);
    println!("hash mismatches {} compared {} common {} r_end_missing {}", rep.set_hash_mismatches, rep.sets_compared, rep.common_sets, rep.r_end_missing);
    for (slot, m, _) in &rep.per_station {
        println!("slot {} frames {} dsframes {} ticks {} stalls {} longest {} hist {:?} rounds_rx {} replies_rx {} L {} k {} j {}", slot, m.frames, m.ds_frames, m.ticks, m.stall_frames, m.longest_stall, m.stall_hist, m.rounds_rx, m.replies_rx, m.l, m.k, m.j);
    }
    for s in &snap.per_session {
        println!("sess slot {} srtt {} min {} loss {} retx {} rto {} tlp {} rack {} echo {} dup {} deferred {} ackonly {} dgtx {}", s.slot, s.srtt_us, s.min_rtt_us, s.rx_loss_ppm, s.link.r_retx, s.link.r_rto_events, s.link.r_tlp, s.link.r_rack_lost, s.link.r_echo_lost, s.link.r_rx_dup, s.link.budget_deferred, s.link.ack_only_tx, s.link.dgrams_tx);
    }
}

#[test]
fn impaired_internet_8_stations() {
    let mut cfg = base_cfg(150.0);
    cfg.lobby_secs = 65.0;
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    rc.l_policy = LPolicy::auto(blt2_net::dsseq::L_MAX);
    let imp = ImpairConfig::parse("delay=50,jitter=10,geloss=0.02:4,outage=20000:300,seed=11").unwrap();
    let mut net = SimNet::new(&cfg, rc, &imp, &imp);
    let rep = net.run_probe(5.0);
    report(&net, &rep);
    let snap = net.relay.snapshot();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
    assert_eq!(rep.r_end_missing, 0);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i3_asserts, 0);
    assert!(rep.per_station.iter().all(|x| x.1.l >= 2 && x.1.l <= blt2_net::dsseq::L_MAX));
}

/// The lobby with a wider reply window under the gate impairment
/// (50 +- 10 ms one-way, 2% burst loss, 300 ms outage every 20 s): the
/// E0 sweep values W = 4, 8, 15, 25. Before the fix W >= 15 overflowed
/// the parent's 64-record R queue and the relay dropped the host.
#[test]
fn wide_reply_window_gate_impairment() {
    for (w, seed) in [(4u32, 41u64), (8, 42), (15, 77), (25, 78)] {
        let mut cfg = base_cfg(100.0);
        cfg.lobby_secs = 70.0;
        cfg.w = w;
        cfg.seed = seed;
        let mut rc = RelayConfig::dedicated();
        rc.strict = true;
        rc.l_policy = LPolicy::auto(blt2_net::dsseq::L_MAX);
        let imp = ImpairConfig::parse(&format!("delay=50,jitter=10,geloss=0.02:4,outage=20000:300,seed={}", seed)).unwrap();
        let mut net = SimNet::new(&cfg, rc, &imp, &imp);
        let rep = net.run_probe(8.0);
        let c = net.relay.counters.clone();
        let rounds: u64 = rep.per_station.iter().map(|x| x.1.rounds_rx).sum();
        println!(
            "W={} rounds_rx(children)={} r_backlogged={} peak={} r_cap={} ds_halted={} checks={:?}",
            w, rounds, c.r_backlogged, c.r_backlog_peak, c.r_cap_violations, c.ds_halted, rep.checks
        );
        assert_eq!(rep.checks.failures(), 0, "W={} {:?}", w, rep.checks);
        assert_eq!(rep.set_hash_mismatches, 0, "W={}", w);
        assert_eq!(rep.r_end_missing, 0, "W={}", w);
        assert!(rep.common_sets > 500, "W={} common sets {}", w, rep.common_sets);
        assert_eq!(c.r_cap_violations + c.sessions_violation + c.violations + c.ds_halted + c.ds_window_overrun, 0, "W={} {:?}", w, c);
        assert_eq!(c.ds_opened, 1, "W={}", w);
    }
}

/// The M1 gate scenario on the deterministic network: 8 stations, 60 Hz,
/// RTT 100 +- 20 ms, 2% Gilbert-Elliott burst loss (mean burst 4), one
/// 300 ms outage every 20 s per link, 30 minutes, late join of slot 7 and a
/// NAT rebind are covered by the real-UDP netprobe run; here the point is
/// determinism and length. Run with `-- --ignored`.
#[test]
#[ignore]
fn gate_30min_sim() {
    let mut cfg = base_cfg(1800.0);
    cfg.lobby_secs = 65.0;
    cfg.seed = 30;
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    rc.l_policy = LPolicy::auto(blt2_net::dsseq::L_MAX);
    let imp = ImpairConfig::parse("delay=50,jitter=10,geloss=0.02:4,outage=20000:300,seed=30").unwrap();
    let mut net = SimNet::new(&cfg, rc, &imp, &imp);
    let rep = net.run_probe(8.0);
    report(&net, &rep);
    let snap = net.relay.snapshot();
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
    assert!(rep.common_sets > 50_000, "{}", rep.common_sets);
    assert_eq!(rep.r_end_missing, 0);
    assert_eq!(snap.counters.i1_asserts + snap.counters.i2_asserts + snap.counters.i3_asserts, 0);
}

/// Late join into a running DataSharing session over an impaired network:
/// the joiner gets K = newest + 1, J = K + L and everyone stays consistent.
#[test]
fn late_join_impaired() {
    let mut cfg = base_cfg(60.0);
    cfg.lobby_secs = 8.0;
    cfg.late_join_slot = Some(7);
    cfg.late_join_secs = 20.0;
    let mut rc = RelayConfig::lan();
    rc.strict = true;
    rc.l_policy = LPolicy::Fixed(6);
    let imp = ImpairConfig::parse("delay=20,jitter=5,geloss=0.01:3,seed=4").unwrap();
    let mut net = SimNet::new(&cfg, rc, &imp, &imp);
    let rep = net.run_probe(5.0);
    report(&net, &rep);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(rep.set_hash_mismatches, 0);
    let late = rep.per_station.iter().find(|x| x.0 == 7).unwrap();
    assert!(late.1.k > 0, "late joiner K {}", late.1.k);
    assert_eq!(late.1.j - late.1.k, 6);
    assert_eq!(net.relay.counters.ds_late_joins, 1);
}

/// NAT rebinding mid-match in the simulated network.
#[test]
fn rebind_mid_match_sim() {
    let cfg = base_cfg(40.0);
    let mut rc = RelayConfig::lan();
    rc.strict = true;
    let imp = ImpairConfig::parse("delay=5,jitter=2,seed=8").unwrap();
    let mut net = SimNet::new(&cfg, rc, &imp, &imp);
    net.run_secs(20.0);
    net.rebind(3, 9);
    let rep = net.run_probe(5.0);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    assert_eq!(net.relay.counters.path_migrations, 1);
    assert!(net.relay.counters.path_validated >= 9);
}
