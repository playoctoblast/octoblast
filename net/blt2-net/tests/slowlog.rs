//! SLOWLOG (3.1): the per-member `tick_member` records and `blt2-evlog
//! --members`, on the deterministic in-memory network (SimNet): eight
//! stations, one with a spiky link (Poisson outages that hold packets), the
//! others clean. The log must name the spiky station as the one the room
//! waited for and show the speed drop; with all links clean no window is
//! flagged. Window accounting and the blame rule have unit tests in
//! `src/slowlog.rs`.

use blt2_net::evlog::{Ev, LINE_MAX_MEMBER};
use blt2_net::impair::{ImpairConfig, Impairer, OutagePlan};
use blt2_net::probe::ProbeConfig;
use blt2_net::relay::{LPolicy, RelayConfig};
use blt2_net::simnet::SimNet;
use serde_json::Value;

const RUN: &str = "51051051";
const BAD: usize = 3;

/// 8 stations, `secs` of match, L fixed (50 ms at 3), the
/// event log on; `bad` replaces station BAD's link.
fn run(bad: Option<&str>, secs: f64) -> Vec<Ev> {
    let v: Vec<(usize, &str)> = bad.map(|b| (BAD, b)).into_iter().collect();
    run_links(&v, secs, 3)
}

/// Same, with any number of replaced links (slot, spec).
fn run_links(links: &[(usize, &str)], secs: f64, l: u32) -> Vec<Ev> {
    let cfg = ProbeConfig { stations: 8, lobby_secs: 8.0, run_secs: secs, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    rc.evlog = true;
    rc.l_policy = LPolicy::Fixed(l);
    let good = ImpairConfig::parse("delay=8,jitter=2,seed=21").unwrap();
    let mut net = SimNet::new(&cfg, rc, &good, &good);
    for &(slot, spec) in links {
        let imp = ImpairConfig::parse(spec).unwrap();
        let plan = OutagePlan::new(imp.outage.clone(), imp.seed ^ (slot as u64 * 977)).for_link(&imp, net.now);
        net.up[slot] = Impairer::with_outage(imp.clone(), plan.clone());
        net.down[slot] = Impairer::with_outage(imp, plan);
    }
    let rep = net.run_probe(3.0);
    assert_eq!(rep.checks.failures(), 0, "{:?}", rep.checks);
    net.relay.evlog.take().0
}

fn lines(evs: &[Ev]) -> String {
    evs.iter().map(|e| e.line(RUN)).collect::<Vec<_>>().join("\n") + "\n"
}

fn cli(args: &[&str], stdin: &str) -> String {
    use std::io::Write;
    let mut c = std::process::Command::new(env!("CARGO_BIN_EXE_blt2-evlog"));
    c.args(args).stdin(std::process::Stdio::piped()).stdout(std::process::Stdio::piped());
    let mut ch = c.spawn().unwrap();
    ch.stdin.take().unwrap().write_all(stdin.as_bytes()).unwrap();
    let o = ch.wait_with_output().unwrap();
    assert!(o.status.success());
    String::from_utf8(o.stdout).unwrap()
}

/// (slot, wait_ms, last) summed over the tick_member records.
fn totals(evs: &[Ev]) -> Vec<(u64, u64, u64)> {
    let mut t = std::collections::BTreeMap::<u64, (u64, u64)>::new();
    for e in evs.iter().filter(|e| e.ev == "tick_member") {
        let m = &e.f.iter().find(|(k, _)| *k == "m").unwrap().1;
        for row in m.as_array().unwrap() {
            let r = row.as_array().unwrap();
            let x = t.entry(r[0].as_u64().unwrap()).or_default();
            x.0 += r[7].as_u64().unwrap();
            x.1 += r[6].as_u64().unwrap();
        }
    }
    t.into_iter().map(|(s, (w, l))| (s, w, l)).collect()
}

#[test]
fn a_spiky_link_is_named_and_the_speed_drop_is_flagged() {
    // a spiky stretch of 40 s (like the live 6 Nov session: about 30 s
    // every 2 minutes), calm before and after
    let evs = run(Some("delay=15,jitter=3,poutage=1.5:80:190:hold,start=50000,stop=90000,seed=7"), 150.0);
    let tr = evs.iter().filter(|e| e.ev == "tick_ratio").count();
    let tm: Vec<&Ev> = evs.iter().filter(|e| e.ev == "tick_member").collect();
    assert!(tr >= 12, "{}", tr);
    assert_eq!(tm.len(), tr, "one tick_member per tick_ratio window");
    for e in &tm {
        assert!(e.line(RUN).len() <= LINE_MAX_MEMBER);
    }
    // the spiky station is the one the room waited for: most waits, most
    // times last, more than all the others together
    let t = totals(&evs);
    println!("(slot, wait_ms, last) {:?}", t);
    let bad = t.iter().find(|x| x.0 == BAD as u64).unwrap();
    let others: u64 = t.iter().filter(|x| x.0 != BAD as u64).map(|x| x.1).sum();
    assert!(t.iter().all(|x| x.1 <= bad.1), "{:?}", t);
    assert!(bad.1 > others, "{:?}", t);
    // the CLI names it and flags the slow windows
    let out = cli(&["--members"], &lines(&evs));
    println!("{}", out);
    assert!(out.contains("who did the room wait for"));
    let first = out.lines().skip_while(|l| !l.starts_with("slot aid")).nth(1).unwrap();
    assert!(first.trim_start().starts_with("3 "), "{}", first);
    let ranking = out.lines().skip_while(|l| !l.starts_with("who did")).nth(1).unwrap();
    assert!(ranking.contains("1. slot 3"), "{}", ranking);
    let slow_rank = out.lines().skip_while(|l| !l.starts_with("who did the room wait for while")).nth(1).unwrap();
    assert!(slow_rank.contains("1. slot 3"), "{}", slow_rank);
    assert!(slow_rank.contains("(9") || slow_rank.contains("(100%"), "{}", slow_rank);
    let slow: Vec<&str> = out.lines().filter(|l| l.contains("SLOW window")).collect();
    assert!(!slow.is_empty(), "no slow window flagged:\n{}", out);
    assert!(slow.len() < tm.len() / 2, "only the spiky stretch is flagged: {} of {}", slow.len(), tm.len());
    assert!(slow.iter().all(|l| l.contains("waited for slot 3")), "{:?}", slow);
    // the calm windows run at full speed (ratio >= 0.95) and the flagged
    // ones are the ones inside the spiky stretch
    let ratios: Vec<(u64, f64)> = tm
        .iter()
        .filter_map(|e| {
            let f = |k: &str| e.f.iter().find(|(x, _)| *x == k).map(|(_, v)| v.clone()).unwrap();
            Some((f("w").as_u64()?, f("ratio").as_f64()?))
        })
        .collect();
    println!("window ratios {:?}", ratios);
    assert!(ratios.iter().filter(|x| x.1 >= 0.95).count() >= 5, "{:?}", ratios);
    // JSON agrees
    let j = cli(&["--members", "--json"], &lines(&evs));
    let v: Value = serde_json::from_str(j.lines().next().unwrap()).unwrap();
    assert_eq!(v["members"][0]["slot"], 3);
    assert!(v["members"][0]["slow_share"].as_f64().unwrap() > 0.9);
    assert!(v["flagged"].as_u64().unwrap() >= 1);
    assert!(v["slow"][0]["ratio"].as_f64().unwrap() < 0.95);
    assert!(v["members"][0]["rtt_p95"].as_f64().unwrap() >= v["members"][1]["rtt_p95"].as_f64().unwrap());
}

#[test]
fn clean_links_flag_nothing_and_blame_no_one_much() {
    let evs = run(None, 60.0);
    let tm = evs.iter().filter(|e| e.ev == "tick_member").count();
    assert!(tm >= 4, "{}", tm);
    let out = cli(&["--members"], &lines(&evs));
    assert!(!out.contains("SLOW window"), "{}", out);
    // every window: the room runs at full speed
    for e in evs.iter().filter(|e| e.ev == "tick_member") {
        let speed = e.f.iter().find(|(k, _)| *k == "speed").unwrap().1.as_f64().unwrap();
        assert!(speed > 0.9 || e.f.iter().any(|(k, v)| *k == "dur" && v.as_f64().unwrap() < 10.0), "{:?}", e);
    }
    // the log is off by default: nothing is recorded
    let cfg = ProbeConfig { stations: 4, lobby_secs: 4.0, run_secs: 25.0, seed: 5, ..Default::default() };
    let mut rc = RelayConfig::dedicated();
    rc.strict = true;
    let none = ImpairConfig::default();
    let mut net = SimNet::new(&cfg, rc, &none, &none);
    net.run_probe(2.0);
    assert!(net.relay.evlog.take().0.is_empty());
}

/// The normal VPS case: one member has a steady high-latency link (slot 5,
/// like a far Wi-Fi player: always the last input of every set) and a
/// different member (slot 3) has a spiky link. The steady one paces the
/// composer but does not slow the room (L = 5, the live ceiling, covers
/// its ~68 ms round trip); the log must name the spiky one.
#[test]
fn a_steady_slow_link_is_not_blamed_for_a_spiky_one() {
    let evs = run_links(
        &[
            (5, "delay=34,jitter=2,seed=33"),
            (3, "delay=20,jitter=3,poutage=1.5:80:190:hold,start=50000,stop=90000,seed=7"),
        ],
        150.0,
        5,
    );
    let t = totals(&evs);
    println!("(slot, wait_ms, last) {:?}", t);
    let out = cli(&["--members"], &lines(&evs));
    println!("{}", out);
    let slow_rank = out.lines().skip_while(|l| !l.starts_with("who did the room wait for while")).nth(1).unwrap();
    assert!(slow_rank.contains("1. slot 3"), "{}", slow_rank);
    let slow: Vec<&str> = out.lines().filter(|l| l.contains("SLOW window")).collect();
    assert!(!slow.is_empty(), "no slow window flagged:\n{}", out);
    assert!(slow.iter().all(|l| l.contains("waited for slot 3")), "{:?}", slow);
    // the pacer is last often, but its summed wait stays small
    let pacer = t.iter().find(|x| x.0 == 5).unwrap();
    let spiky = t.iter().find(|x| x.0 == 3).unwrap();
    assert!(spiky.1 > pacer.1, "{:?}", t);
    assert!(slow_rank.contains("(7") || slow_rank.contains("(8") || slow_rank.contains("(9"), "{}", slow_rank);
    // control: the steady slow link alone flags nothing and has a tiny wait
    let evs = run_links(&[(5, "delay=34,jitter=2,seed=33")], 80.0, 5);
    let out = cli(&["--members"], &lines(&evs));
    assert!(!out.contains("SLOW window"), "{}", out);
    let t = totals(&evs);
    let pacer = t.iter().find(|x| x.0 == 5).unwrap();
    assert!(pacer.1 < 8_000, "pacer summed wait {} ms of ~70 s: {:?}", pacer.1, t);
}
