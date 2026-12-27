//! netprobe: fake parent/children/DataSharing stations driving a relay over
//! real UDP (or the in-memory network with `--simulated`), with per-link
//! impairment, attack injection and a pass/fail verdict for the M1 gate.
//!
//! ```text
//! netprobe [--server HOST:PORT --dev-secret TEXT --room NAME --server-stats PATH]
//!          [--mode lan|dedicated] [--stations 8] [--secs 60] [--lobby-secs 10]
//!          [--drain-secs 6] [--sim SPEC] [--sim-up SPEC] [--sim-down SPEC]
//!          [--w 1] [--late-join SLOT:SECS] [--rebind SLOT:SECS] [--attack]
//!          [--simulated] [--seed N] [--report PATH] [--l 2|N|auto] [--l-max 5]
//!          [--server-stats-log PATH] [--quiet] [--set-redundancy N] [--ds-recovery fast|legacy]
//!          [--tickets FILE] [--kill SLOT:SECS]
//! ```
//! `--kill SLOT:SECS` (K1, blt2-2.0/docs/WP4_K1.md): child SLOT goes dead at
//! SECS (no datagram either way); the relay must make it a statue: every
//! other station keeps receiving sets whose SLOT record is the statue
//! recipe, nobody gets a DISASSOC / DS_CLOSE, the run passes as without it.
//! `--kill 0:SECS` (V3-HOSTMIG F2): the parent goes dead; the relay must make
//! it a host statue (embedded relay: `--hostmig on|off`, default as the
//! build, `--hostmig-min-live N`): every child keeps receiving sets whose
//! aid 0 record is the host statue recipe of the lead's record, and the
//! relay's empty WM_ROUNDs; nobody gets a DISASSOC / DS_CLOSE / LOST.
//! `--tickets FILE` (M8 gates): one `b2t1.` ticket per line, line i = slot i,
//! as issued by a dedicated lobby (StartGame -> LaunchInstruction.ticket);
//! used instead of the dev tickets, so netprobe can drive a production
//! server that has no dev rooms (also for `--attack` and `--rebind`).
//! Without `--server` the relay runs embedded in this process (own thread,
//! own UDP socket on 127.0.0.1).

use std::net::{SocketAddr, UdpSocket};
use std::time::{Duration, Instant};

use blt2_net::impair::{ImpairConfig, ImpairStats, Impairer, OutagePlan};
use blt2_net::probe::{evaluate, ProbeConfig, ProbeReport, Station};
use blt2_net::proto::crypto::Ticket;
use blt2_net::proto::wire::*;
use blt2_net::relay::{parse_l_policy, RelayConfig, RelaySnapshot};
use blt2_net::rng::Rng;
use blt2_net::server::{spawn_relay, RelayOptions};
use blt2_net::simnet::SimNet;
use blt2_net::stats::{Hist, HistSummary};
use blt2_net::util::{os_random_u64, unix_ms, Args, Clock};

#[derive(serde::Serialize)]
struct LinkReport {
    slot: u8,
    up: ImpairStats,
    down: ImpairStats,
    rtt_us: HistSummary,
    srtt_us: u64,
    client_link: blt2_net::transport::LinkStats,
}

#[derive(serde::Serialize, Default)]
struct AttackReport {
    garbage_sent: u64,
    spoofed_sent: u64,
    replayed_other_addr: u64,
    replayed_same_addr: u64,
    hello_replays: u64,
    hello_unknown: u64,
    hello_bad_tag: u64,
    hello_stale: u64,
    bytes_received_by_attacker: u64,
    counters_before: Option<blt2_net::relay::RelayCounters>,
}

#[derive(serde::Serialize)]
struct FullReport {
    args: Vec<String>,
    wall_secs: f64,
    probe: ProbeReport,
    links: Vec<LinkReport>,
    server: Option<RelaySnapshot>,
    attack: Option<AttackReport>,
    verdict: Vec<(String, bool, String)>,
    pass: bool,
}

fn usage() -> ! {
    eprintln!("see the doc comment in src/bin/netprobe.rs");
    std::process::exit(2)
}

fn impair_cfg(args: &Args, key: &str) -> Option<ImpairConfig> {
    args.get(key).map(|s| {
        ImpairConfig::parse(&s).unwrap_or_else(|e| {
            eprintln!("{}: {}", key, e);
            std::process::exit(2)
        })
    })
}

fn parse_pair(s: &str) -> Option<(u8, f64)> {
    let (a, b) = s.split_once(':')?;
    Some((a.parse().ok()?, b.parse().ok()?))
}

fn main() {
    let args = Args::from_env();
    if args.has("--help") || args.has("-h") {
        usage();
    }
    let argv = args.items.clone();
    let stations: usize = args.parse("--stations", 8usize).clamp(2, 8);
    let secs: f64 = args.parse("--secs", 60.0);
    let lobby_secs: f64 = args.parse("--lobby-secs", 10.0f64.min(secs / 3.0));
    let drain: f64 = args.parse("--drain-secs", 6.0);
    let seed: u64 = args.parse("--seed", 1u64);
    let w: u32 = args.parse("--w", 1u32);
    let quiet = args.has("--quiet");
    let simulated = args.has("--simulated");
    let attack = args.has("--attack");
    let server: Option<SocketAddr> = args.get("--server").map(|s| s.parse().unwrap_or_else(|_| usage()));
    let dev_secret = args.get("--dev-secret").unwrap_or_else(|| "netprobe-dev-secret".into());
    let room = args.get("--room").unwrap_or_else(|| "PROBE".into());
    let server_stats = args.get("--server-stats");
    let server_stats_log = args.get("--server-stats-log");
    let report_path = args.get("--report");
    let mode_s = args.get("--mode").unwrap_or_else(|| "dedicated".into());
    let l_arg = args.get("--l");
    let l_max: u32 = args.parse("--l-max", blt2_net::dsseq::L_AUTO_MAX_DEFAULT);
    let set_red: usize = args.parse("--set-redundancy", 4usize);
    let kick_after: Option<u64> = args.get("--ds-kick-after-us").and_then(|v| v.parse().ok());
    let ds_legacy = match args.get("--ds-recovery").as_deref() {
        None | Some("fast") => false,
        Some("legacy") => true,
        Some(_) => usage(),
    };
    let both = impair_cfg(&args, "--sim").unwrap_or_default();
    let up_cfg = impair_cfg(&args, "--sim-up").unwrap_or_else(|| both.clone());
    let down_cfg = impair_cfg(&args, "--sim-down").unwrap_or_else(|| both.clone());
    let late = args.get("--late-join").and_then(|s| parse_pair(&s));
    let rebind = args.get("--rebind").and_then(|s| parse_pair(&s));
    let kill = args.get("--kill").and_then(|s| parse_pair(&s));
    let hostmig = match args.get("--hostmig").as_deref() {
        None => None,
        Some("on") => Some(true),
        Some("off") => Some(false),
        Some(_) => usage(),
    };
    let hm_min_live: Option<usize> = args.get("--hostmig-min-live").and_then(|v| v.parse().ok());
    let tickets: Option<Vec<Ticket>> = args.get("--tickets").map(|p| {
        let txt = std::fs::read_to_string(&p).unwrap_or_else(|e| {
            eprintln!("--tickets {}: {}", p, e);
            std::process::exit(2)
        });
        txt.lines()
            .filter(|l| !l.trim().is_empty())
            .map(|l| {
                Ticket::parse(l).unwrap_or_else(|| {
                    eprintln!("--tickets: not a b2t1 ticket line");
                    std::process::exit(2)
                })
            })
            .collect()
    });
    if let Some(t) = tickets.as_ref() {
        if t.len() < stations {
            eprintln!("--tickets: {} tickets for {} stations", t.len(), stations);
            std::process::exit(2)
        }
    }
    let unknown: Vec<String> = args.unused();
    if !unknown.is_empty() {
        eprintln!("unknown arguments: {:?}", unknown);
        usage();
    }

    let mut pc = ProbeConfig {
        stations,
        lobby_secs,
        run_secs: secs,
        w,
        seed,
        ..Default::default()
    };
    if let Some((slot, t)) = late {
        pc.late_join_slot = Some(slot);
        pc.late_join_secs = t;
    }
    if let Some((slot, t)) = kill {
        if slot as usize >= stations {
            eprintln!("--kill: a slot 0..{} (0 = the parent: host statue)", stations - 1);
            std::process::exit(2)
        }
        pc.kill_slot = Some(slot);
        pc.kill_secs = t;
    }
    let mut rc = if mode_s == "lan" {
        RelayConfig::lan()
    } else {
        RelayConfig::dedicated()
    };
    rc.set_redundancy = set_red.clamp(1, 4);
    rc.ds_kick_after_us = kick_after.unwrap_or(rc.ds_kick_after_us);
    if ds_legacy {
        // M8 A/B: the M5/M6 DS_SET recovery (no fill, no gap resend, 8x backoff)
        rc.set_fill = false;
        rc.ds_gap_kick_us = 0;
        rc.ds_backoff_max_shift = 3;
    }
    if let Some(h) = hostmig {
        rc.host_statue = h;
    }
    if let Some(m) = hm_min_live {
        rc.host_statue_min_live = m.clamp(1, 7);
    }
    rc.l_policy = parse_l_policy(l_arg.clone(), l_max).unwrap_or_else(|e| {
        eprintln!("{}", e);
        std::process::exit(2)
    });

    let t_wall = Instant::now();
    let start_unix_ms = unix_ms();
    let (probe, links, server_snap, attack_rep) = if simulated {
        let mut net = SimNet::new(&pc, rc, &up_cfg, &down_cfg);
        let rep = net.run_probe(drain);
        let links = net
            .stations
            .iter()
            .enumerate()
            .map(|(i, s)| LinkReport {
                slot: s.slot,
                up: net.up[i].stats.clone(),
                down: net.down[i].stats.clone(),
                rtt_us: s.client.link().rtt.hist.summary(),
                srtt_us: s.client.link().rtt.srtt_us(),
                client_link: s.client.link().stats.clone(),
            })
            .collect();
        (rep, links, Some(net.relay.snapshot()), None)
    } else {
        run_udp(
            &pc, rc, server, &dev_secret, &room, &up_cfg, &down_cfg, drain, quiet, attack, rebind, server_stats,
            tickets.as_deref(),
        )
    };
    let wall = t_wall.elapsed().as_secs_f64();

    // verdict
    let mut v: Vec<(String, bool, String)> = Vec::new();
    let c = &probe.checks;
    v.push((
        "R lane: 0 losses / reorders / duplicates (app level)".into(),
        c.r_loss + c.r_reorder + c.r_dup + probe.r_end_missing == 0,
        format!(
            "loss={} reorder={} dup={} end_missing={} corrupt={} misrouted={}",
            c.r_loss, c.r_reorder, c.r_dup, probe.r_end_missing, c.r_corrupt, c.r_misrouted
        ),
    ));
    v.push((
        "R lane: contents intact, each child got exactly its packets".into(),
        c.r_corrupt + c.r_misrouted == 0,
        format!("corrupt={} misrouted={}", c.r_corrupt, c.r_misrouted),
    ));
    v.push((
        "F lane: 0 gaps".into(),
        c.f_gap + c.f_missing_at_end + c.ds_lost == 0,
        format!("gap={} missing_at_end={} ds_lost={}", c.f_gap, c.f_missing_at_end, c.ds_lost),
    ));
    v.push((
        "Identical set hashes on all stations".into(),
        probe.set_hash_mismatches == 0 && probe.common_sets > 0,
        format!(
            "mismatches={} sets_compared={} sets_common_to_all={}",
            probe.set_hash_mismatches, probe.sets_compared, probe.common_sets
        ),
    ));
    v.push((
        "Station-side I1/I2/I3 checks".into(),
        c.i1 + c.i2 + c.i3 + c.lag_mismatch == 0,
        format!("i1={} i2={} i3={} lag_mismatch={}", c.i1, c.i2, c.i3, c.lag_mismatch),
    ));
    v.push((
        "No unexpected disassociation / reject".into(),
        c.unexpected_disassoc + c.rejected == 0,
        format!("unexpected_disassoc={} rejected={}", c.unexpected_disassoc, c.rejected),
    ));
    if let Some(s) = server_snap.as_ref() {
        v.push((
            "Server I1/I3 asserts never fire".into(),
            s.counters.i1_asserts + s.counters.i2_asserts + s.counters.i3_asserts == 0,
            format!(
                "i1={} i2={} i3={} (I1 causality and the re-send hash check are real checks; \
                 the I2/I3 composition asserts are structural)",
                s.counters.i1_asserts, s.counters.i2_asserts, s.counters.i3_asserts
            ),
        ));
        let cs = &s.counters;
        v.push((
            "DataSharing ran without halt or window overrun; no violation, queue cap or drop".into(),
            cs.ds_opened >= 1
                && cs.ds_halted == 0
                && cs.ds_window_overrun == 0
                && cs.violations == 0
                && cs.r_cap_violations == 0
                && cs.sessions_violation == 0,
            format!(
                "ds_opened={} ds_halted={} ds_window_overrun={} violations={} r_cap_violations={} \
                 sessions_violation={} r_backlogged={} r_backlog_peak={} replies_without_round={}",
                cs.ds_opened,
                cs.ds_halted,
                cs.ds_window_overrun,
                cs.violations,
                cs.r_cap_violations,
                cs.sessions_violation,
                cs.r_backlogged,
                cs.r_backlog_peak,
                cs.replies_without_round
            ),
        ));
        if !simulated {
            // per-interval p99 over the DataSharing phase (informational:
            // the criterion is the whole-run p99, provisional until the
            // VPS measurement, see GATE_REPORT)
            let ds_open_ms = probe
                .per_station
                .iter()
                .map(|x| x.1.ds_open_at_ms)
                .filter(|&t| t > 0)
                .min();
            let iv = match (server_stats_log.as_ref(), ds_open_ms) {
                (Some(p), Some(t)) => interval_p99(p, start_unix_ms + t + 5_000, start_unix_ms + (secs * 1000.0) as u64),
                _ => None,
            };
            v.push((
                "Added server latency p99 <= 1 ms (provisional: environment-sensitive)".into(),
                s.added_latency_us.p99 <= 1000 && s.added_latency_us.count > 0,
                format!(
                    "count={} p50={}us p90={}us p99={}us p999={}us max={}us; {}",
                    s.added_latency_us.count,
                    s.added_latency_us.p50,
                    s.added_latency_us.p90,
                    s.added_latency_us.p99,
                    s.added_latency_us.p999,
                    s.added_latency_us.max,
                    iv.unwrap_or_else(|| "per-interval: n/a (pass --server-stats-log)".into())
                ),
            ));
        }
    }
    if let (Some(a), Some(s)) = (attack_rep.as_ref(), server_snap.as_ref()) {
        let b = a.counters_before.clone().unwrap_or_default();
        let d = |x: u64, y: u64| x.saturating_sub(y);
        let hello_rej = d(s.counters.hello_replay, b.hello_replay)
            + d(s.counters.hello_unknown_ticket, b.hello_unknown_ticket)
            + d(s.counters.hello_bad_tag, b.hello_bad_tag)
            + d(s.counters.hello_stale, b.hello_stale)
            + d(s.counters.hello_rate_limited, b.hello_rate_limited);
        let rebinds = if rebind.map_or(false, |(_, t)| t * 1e6 >= 0.0) { 1 } else { 0 };
        let ok = a.bytes_received_by_attacker == 0
            && d(s.counters.bad_tag, b.bad_tag) >= a.spoofed_sent
            && d(s.counters.replayed, b.replayed) >= a.replayed_other_addr + a.replayed_same_addr
            && d(s.counters.path_migrations, b.path_migrations) <= rebinds
            && hello_rej >= a.hello_replays + a.hello_unknown + a.hello_bad_tag + a.hello_stale
            && d(s.counters.hello_ok, b.hello_ok) == 0
            && d(s.counters.sessions_created, b.sessions_created) == 0;
        v.push((
            "Spoofed / replayed datagrams rejected, nothing reflected".into(),
            ok,
            format!(
                "spoofed={} -> bad_tag+{}; replayed={}+{} -> replayed+{}; garbage={} -> malformed+{} unknown_session+{}; \
                 hello: replay={} -> +{}, unknown={} -> +{}, bad_tag={} -> +{}, stale={} -> +{}; \
                 attacker received {} bytes; path_migrations +{}",
                a.spoofed_sent,
                d(s.counters.bad_tag, b.bad_tag),
                a.replayed_other_addr,
                a.replayed_same_addr,
                d(s.counters.replayed, b.replayed),
                a.garbage_sent,
                d(s.counters.malformed, b.malformed),
                d(s.counters.unknown_session, b.unknown_session),
                a.hello_replays,
                d(s.counters.hello_replay, b.hello_replay),
                a.hello_unknown,
                d(s.counters.hello_unknown_ticket, b.hello_unknown_ticket),
                a.hello_bad_tag,
                d(s.counters.hello_bad_tag, b.hello_bad_tag),
                a.hello_stale,
                d(s.counters.hello_stale, b.hello_stale),
                a.bytes_received_by_attacker,
                d(s.counters.path_migrations, b.path_migrations)
            ),
        ));
    }
    if rebind.is_some() {
        if let Some(s) = server_snap.as_ref() {
            v.push((
                "Address change: migrated and path-validated".into(),
                s.counters.path_migrations >= 1 && s.counters.path_validated >= stations as u64 + 1,
                format!(
                    "path_migrations={} path_validated={} amp_limited={}",
                    s.counters.path_migrations, s.counters.path_validated, s.counters.amp_limited
                ),
            ));
        }
    }
    if let Some((0, kt)) = kill {
        // V3-HOSTMIG F2: the dead parent became a host statue every child saw
        let kids: Vec<&(u8, blt2_net::probe::Metrics, blt2_net::probe::Checks)> =
            probe.per_station.iter().filter(|x| x.0 != 0).collect();
        let seen_all = kids.iter().all(|x| x.1.hm_statue_records > 0 && x.1.hm_phantom_rounds > 0);
        let k1_bad: u64 = kids.iter().map(|x| x.2.k1_bad).sum();
        let hm = server_snap.as_ref().map(|s| s.counters.hostmig.clone()).unwrap_or_default();
        let stalls: Vec<(u8, f64)> = kids.iter().map(|x| (x.0, x.1.longest_stall as f64 * 16.715 / 1000.0)).collect();
        v.push((
            format!("HOSTMIG: the parent (slot 0, dead at {:.0} s) became a host statue; the children kept playing", kt),
            seen_all && k1_bad == 0 && (server_snap.is_none() || (hm.statues == 1 && hm.refused == 0 && hm.phantom_rounds > 0)),
            format!(
                "host statue records per child {:?}; released {:?}; relay rounds per child {:?}; k1_bad {}; longest stall (s) {:?}; relay hostmig {:?}",
                kids.iter().map(|x| (x.0, x.1.hm_statue_records)).collect::<Vec<_>>(),
                kids.iter().map(|x| (x.0, x.1.hm_released)).collect::<Vec<_>>(),
                kids.iter().map(|x| (x.0, x.1.hm_phantom_rounds)).collect::<Vec<_>>(),
                k1_bad,
                stalls,
                hm
            ),
        ));
    } else if let Some((ks, _)) = kill {
        // K1: the dead child became a statue that every live station saw
        let live: Vec<&(u8, blt2_net::probe::Metrics, blt2_net::probe::Checks)> =
            probe.per_station.iter().filter(|x| x.0 != ks).collect();
        let seen_all = live.iter().filter(|x| x.0 != 0).all(|x| x.1.k1_statue_slots > 0)
            && live.iter().any(|x| x.0 == 0 && x.1.k1_statue_slots > 0);
        let ghosts = live.iter().find(|x| x.0 == 0).map_or(0, |x| x.1.k1_ghost_replies);
        let k1_bad: u64 = live.iter().map(|x| x.2.k1_bad).sum();
        let (st, removed, fallback) = server_snap
            .as_ref()
            .map_or((0, 0, 0), |s| (s.counters.k1_statues, s.counters.k1_statues_removed, s.counters.k1_fallback_native));
        v.push((
            format!("K1: slot {} became a statue; live stations kept playing", ks),
            seen_all && ghosts > 0 && k1_bad == 0 && st == 1 && fallback == 0,
            format!(
                "statue slot records per live station {:?}; released {:?}; parent ghost replies {}; \
                 gap rounds {}; k1_bad {}; relay k1_statues {} removed {} fallback {}",
                live.iter().map(|x| (x.0, x.1.k1_statue_slots)).collect::<Vec<_>>(),
                live.iter().map(|x| (x.0, x.1.k1_released)).collect::<Vec<_>>(),
                ghosts,
                live.iter().find(|x| x.0 == 0).map_or(0, |x| x.1.k1_gap_rounds),
                k1_bad,
                st,
                removed,
                fallback
            ),
        ));
    }
    let pass = v.iter().all(|x| x.1);

    // summary
    println!("\n==== netprobe summary ({} stations, {:.0} s, wall {:.1} s) ====", stations, secs, wall);
    for l in &links {
        println!(
            "slot {} up: sent {} lost_ge {} lost_outage {} outages {} | down: sent {} lost_ge {} lost_outage {} | rtt p50 {:.1} ms p99 {:.1} ms min {:.1} ms",
            l.slot,
            l.up.submitted,
            l.up.lost_ge,
            l.up.lost_outage,
            l.up.outages,
            l.down.submitted,
            l.down.lost_ge,
            l.down.lost_outage,
            l.rtt_us.p50 as f64 / 1000.0,
            l.rtt_us.p99 as f64 / 1000.0,
            l.rtt_us.min as f64 / 1000.0
        );
    }
    for (slot, m, _) in &probe.per_station {
        let speed = if m.ds_frames > 0 {
            m.ticks as f64 / m.ds_frames as f64 * 100.0
        } else {
            0.0
        };
        println!(
            "slot {} L={} K={} J={} ds_frames {} ticks {} ({:.1}%) stalls {} longest {} hist[1,2,3-5,6-10,11-30,31-60,61+]={:?} rounds_rx {} replies_rx {} rounds_sent {}",
            slot, m.l, m.k, m.j, m.ds_frames, m.ticks, speed, m.stall_frames, m.longest_stall, m.stall_hist, m.rounds_rx, m.replies_rx, m.rounds_sent
        );
    }
    if let Some(s) = server_snap.as_ref() {
        let c = &s.counters;
        println!(
            "server: rx {} tx {} sets composed {} sent {} resent {} (echo {} overdue {} timer {}) redundant {} auto_L {} ({:.1} ms) ds_halted {} violations {}",
            c.rx_dgrams,
            c.tx_dgrams,
            c.ds_sets_composed,
            c.ds_sets_sent,
            c.ds_sets_resent,
            c.ds_resend_echo,
            c.ds_resend_overdue,
            c.ds_resend_timer,
            c.ds_sets_redundant,
            c.auto_l_last,
            c.auto_l_ms_last,
            c.ds_halted,
            c.violations
        );
        let (mut retx, mut rto, mut tlp) = (0, 0, 0);
        for p in &s.per_session {
            retx += p.link.r_retx;
            rto += p.link.r_rto_events;
            tlp += p.link.r_tlp;
        }
        println!("server R lane: retransmissions {} rto_events {} tlp {}", retx, rto, tlp);
        println!("server processing (recv -> relay done, no syscalls): {:?}", s.processing_us);
        let deferred: Vec<(u8, u64, u64)> = s
            .per_session
            .iter()
            .map(|p| (p.slot, p.link.budget_deferred, p.link.ack_only_tx))
            .collect();
        println!("server per-session (slot, budget_deferred, ack_only): {:?}", deferred);
    }
    println!("---- verdict ----");
    for (name, ok, detail) in &v {
        println!("[{}] {} :: {}", if *ok { "PASS" } else { "FAIL" }, name, detail);
    }
    println!("OVERALL: {}", if pass { "PASS" } else { "FAIL" });
    if let Some(p) = report_path {
        let full = FullReport {
            args: argv,
            wall_secs: wall,
            probe,
            links,
            server: server_snap,
            attack: attack_rep,
            verdict: v,
            pass,
        };
        if let Ok(j) = serde_json::to_string_pretty(&full) {
            let _ = std::fs::write(&p, j);
            println!("report: {}", p);
        }
    }
    std::process::exit(if pass { 0 } else { 1 });
}

struct RtStation {
    st: Station,
    sock: UdpSocket,
    up: Impairer<Vec<u8>>,
    down: Impairer<Vec<u8>>,
    captured: Vec<Vec<u8>>,
    hello: Option<Vec<u8>>,
}

#[allow(clippy::too_many_arguments)]
fn run_udp(
    pc: &ProbeConfig,
    rc: RelayConfig,
    server: Option<SocketAddr>,
    dev_secret: &str,
    room: &str,
    up_cfg: &ImpairConfig,
    down_cfg: &ImpairConfig,
    drain: f64,
    quiet: bool,
    attack: bool,
    rebind: Option<(u8, f64)>,
    server_stats: Option<String>,
    tickets: Option<&[Ticket]>,
) -> (ProbeReport, Vec<LinkReport>, Option<RelaySnapshot>, Option<AttackReport>) {
    // relay: external or embedded
    let mut embedded = None;
    let server_addr = match server {
        Some(a) => a,
        None => {
            let mut ro = RelayOptions::new(rc);
            ro.advertise_ip = "127.0.0.1".into();
            let h = spawn_relay("127.0.0.1:0".parse().unwrap(), ro).expect("relay");
            let members: Vec<(Ticket, u8, u8)> = (0..pc.stations as u8)
                .map(|s| (Ticket::dev(dev_secret.as_bytes(), room, s), s, if s == 0 { 0 } else { 1 }))
                .collect();
            h.open_room(room, members, u64::MAX / 4, true).expect("open room");
            let a = h.addr;
            embedded = Some(h);
            a
        }
    };
    let clock = Clock::new();
    let start = clock.now_us();
    let mut rts: Vec<RtStation> = Vec::new();
    for slot in 0..pc.stations as u8 {
        let t = match tickets {
            Some(v) => v[slot as usize].clone(),
            None => Ticket::dev(dev_secret.as_bytes(), room, slot),
        };
        let sid = os_random_u64().max(1);
        let st = Station::new(pc, slot, t, sid, unix_ms(), start);
        let sock = UdpSocket::bind("0.0.0.0:0").expect("bind");
        sock.set_nonblocking(true).expect("nonblocking");
        let mut u = up_cfg.clone();
        u.seed = up_cfg.seed.wrapping_mul(31).wrapping_add(pc.seed * 1000 + slot as u64 * 2 + 1);
        let mut d = down_cfg.clone();
        d.seed = down_cfg.seed.wrapping_mul(37).wrapping_add(pc.seed * 1000 + slot as u64 * 2 + 2);
        let plan = OutagePlan::new(u.outage.clone(), u.seed ^ (slot as u64 * 977)).for_link(&u, start);
        let up = Impairer::with_outage(u, plan.clone());
        let down = if d.outage == up_cfg.outage {
            Impairer::with_outage(d, plan)
        } else {
            Impairer::new(d)
        };
        rts.push(RtStation {
            st,
            sock,
            up,
            down,
            captured: Vec::new(),
            hello: None,
        });
    }
    let end = start + ((pc.run_secs + drain) * 1e6) as u64;
    let mut buf = vec![0u8; 2048];
    let mut last_print = start;
    let mut rng = Rng::new(pc.seed ^ 0xA77AC);
    let attacker = if attack {
        let s = UdpSocket::bind("0.0.0.0:0").expect("bind attacker");
        s.set_nonblocking(true).unwrap();
        Some(s)
    } else {
        None
    };
    let mut arep = AttackReport::default();
    let attack_at = start + (pc.run_secs * 0.3 * 1e6) as u64;
    let mut attack_done = !attack;
    let mut rebind_done = rebind.is_none();
    let rebind_at = rebind.map(|(_, t)| start + (t * 1e6) as u64).unwrap_or(u64::MAX);
    let mut snap_before: Option<RelaySnapshot>;
    loop {
        let now = clock.now_us();
        if now >= end {
            break;
        }
        for r in rts.iter_mut() {
            loop {
                match r.sock.recv_from(&mut buf) {
                    Ok((n, _)) => r.down.submit(now, buf[..n].to_vec()),
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
                    Err(_) => break,
                }
            }
        }
        let now = clock.now_us();
        if let Some(ks) = pc.kill_slot {
            if now >= start + (pc.kill_secs * 1e6) as u64 {
                if let Some(r) = rts.get_mut(ks as usize) {
                    if !r.st.killed {
                        r.st.killed = true;
                        if !quiet {
                            eprintln!("[netprobe] K1: slot {} goes dead at {:.1}s", ks, pc.kill_secs);
                        }
                    }
                }
            }
        }
        for r in rts.iter_mut() {
            if r.st.killed {
                // dead: nothing in, nothing out
                let _ = r.down.pop_due(now);
                let _ = r.up.pop_due(now);
                continue;
            }
            for d in r.down.pop_due(now) {
                r.st.on_datagram(now, &d);
            }
            for d in r.st.tick(now) {
                r.up.submit(now, d);
            }
            for d in r.up.pop_due(now) {
                let _ = r.sock.send_to(&d, server_addr);
                // capture datagrams that really reached the server's socket
                if attack && !attack_done {
                    if d.len() == HELLO_LEN && r.hello.is_none() {
                        r.hello = Some(d.clone());
                    } else if d.len() != HELLO_LEN && r.captured.len() < 64 && rng.chance(0.05) {
                        r.captured.push(d);
                    }
                }
            }
        }
        if !rebind_done && now >= rebind_at {
            rebind_done = true;
            let (slot, _) = rebind.unwrap();
            if let Some(r) = rts.get_mut(slot as usize) {
                let s = UdpSocket::bind("0.0.0.0:0").expect("rebind");
                s.set_nonblocking(true).unwrap();
                if !quiet {
                    eprintln!(
                        "[netprobe] slot {} rebinds {:?} -> {:?}",
                        slot,
                        r.sock.local_addr().ok(),
                        s.local_addr().ok()
                    );
                }
                r.sock = s;
            }
        }
        if !attack_done && now >= attack_at {
            attack_done = true;
            snap_before = embedded.as_ref().and_then(|h| h.snapshot());
            if snap_before.is_none() {
                if let Some(p) = server_stats.as_ref() {
                    snap_before = read_stats(p);
                }
            }
            arep.counters_before = snap_before.as_ref().map(|s| s.counters.clone());
            run_attack(attacker.as_ref().unwrap(), server_addr, &mut rts, &mut arep, &mut rng, dev_secret, room, tickets);
        }
        if let Some(a) = attacker.as_ref() {
            while let Ok((n, _)) = a.recv_from(&mut buf) {
                arep.bytes_received_by_attacker += n as u64;
            }
        }
        if !quiet && now >= last_print + 10_000_000 {
            last_print = now;
            let t = (now - start) as f64 / 1e6;
            let ticks: Vec<u64> = rts.iter().map(|r| r.st.metrics.ticks).collect();
            let fails: u64 = rts.iter().map(|r| r.st.checks.failures()).sum();
            eprintln!(
                "[netprobe] t={:.0}s ticks={:?} L={} failures={}",
                t, ticks, rts[0].st.metrics.l, fails
            );
        }
        // sleep until the next event (<= 1 ms)
        let now = clock.now_us();
        let mut next = now + 1000;
        for r in &rts {
            next = next.min(r.st.next_wakeup(now));
            if let Some(t) = r.up.next_due() {
                next = next.min(t);
            }
            if let Some(t) = r.down.next_due() {
                next = next.min(t);
            }
        }
        if next > now {
            std::thread::sleep(Duration::from_micros((next - now).min(1000)));
        }
    }
    // server snapshot. External server: the file it wrote last, read now,
    // i.e. during the drain while every station is still alive (the drain
    // must be longer than the server's --stats-interval). Reading it later
    // would include the teardown: the server drops the silent sessions
    // after T_drop, which halts DataSharing (member loss) and resets the
    // room's epochs.
    let snap = if let Some(h) = embedded {
        h.shutdown()
    } else if let Some(p) = server_stats.as_ref() {
        let age = std::fs::metadata(p)
            .and_then(|m| m.modified())
            .ok()
            .and_then(|t| t.elapsed().ok())
            .map(|d| d.as_secs_f64());
        if !quiet {
            eprintln!("[netprobe] server stats file age {:?} s (drain {} s)", age, drain);
        }
        read_stats(p)
    } else {
        None
    };
    let newest = snap
        .as_ref()
        .and_then(|s| s.per_room.iter().find(|r| r.name == room).and_then(|r| r.ds_newest));
    let mut stations: Vec<Station> = Vec::new();
    let mut links = Vec::new();
    for r in rts {
        links.push(LinkReport {
            slot: r.st.slot,
            up: r.up.stats.clone(),
            down: r.down.stats.clone(),
            rtt_us: r.st.client.link().rtt.hist.summary(),
            srtt_us: r.st.client.link().rtt.srtt_us(),
            client_link: r.st.client.link().stats.clone(),
        });
        stations.push(r.st);
    }
    let rep = evaluate(&mut stations, newest);
    let _ = Hist::new();
    (rep, links, snap, if attack { Some(arep) } else { None })
}

/// Summary of the per-interval p99 lines of `blt2-server --stats-log`
/// whose wall time lies in [from_ms, to_ms].
fn interval_p99(path: &str, from_ms: u64, to_ms: u64) -> Option<String> {
    let text = std::fs::read_to_string(path).ok()?;
    let mut p99: Vec<u64> = Vec::new();
    for line in text.lines() {
        let Ok(j) = serde_json::from_str::<serde_json::Value>(line) else {
            continue;
        };
        let t = j["unix_ms"].as_u64().unwrap_or(0);
        if t < from_ms || t > to_ms || j["latency_us"]["count"].as_u64().unwrap_or(0) == 0 {
            continue;
        }
        p99.push(j["latency_us"]["p99"].as_u64().unwrap_or(0));
    }
    if p99.is_empty() {
        return None;
    }
    let over = p99.iter().filter(|&&x| x > 1000).count();
    let mut sorted = p99.clone();
    sorted.sort_unstable();
    Some(format!(
        "per-interval p99 over {} DataSharing intervals: median {}us, max {}us, {} interval(s) > 1 ms",
        p99.len(),
        sorted[sorted.len() / 2],
        sorted[sorted.len() - 1],
        over
    ))
}

fn read_stats(p: &str) -> Option<RelaySnapshot> {
    let s = std::fs::read_to_string(p).ok()?;
    serde_json::from_str(&s).ok()
}

/// Inject spoofed, replayed and garbage datagrams from a separate socket
/// (and replays from a station's own socket).
#[allow(clippy::too_many_arguments)]
fn run_attack(
    a: &UdpSocket,
    server: SocketAddr,
    rts: &mut [RtStation],
    rep: &mut AttackReport,
    rng: &mut Rng,
    dev_secret: &str,
    room: &str,
    tickets: Option<&[Ticket]>,
) {
    // 1. garbage
    for _ in 0..200 {
        let n = rng.below(1300) as usize;
        let mut b = vec![0u8; n];
        rng.fill(&mut b);
        if n >= 2 && rng.chance(0.5) {
            b[0] = 0xB2;
            b[1] = 0x57;
        }
        let _ = a.send_to(&b, server);
        rep.garbage_sent += 1;
    }
    // 2. spoofed: captured header with a fresh seq and the old tag
    // 3. replays from another address and from the station's own socket
    for r in rts.iter() {
        for d in r.captured.iter().take(25) {
            let mut sp = d.clone();
            if sp.len() >= HEADER_LEN + TAG_LEN {
                let seq = u32::from_le_bytes(sp[12..16].try_into().unwrap());
                sp[12..16].copy_from_slice(&(seq.wrapping_add(100_000)).to_le_bytes());
                let _ = a.send_to(&sp, server);
                rep.spoofed_sent += 1;
            }
            let _ = a.send_to(d, server);
            rep.replayed_other_addr += 1;
            let _ = r.sock.send_to(d, server);
            rep.replayed_same_addr += 1;
        }
    }
    // 4. HELLO replays (live session) from another address
    for r in rts.iter() {
        if let Some(h) = r.hello.as_ref() {
            let _ = a.send_to(h, server);
            rep.hello_replays += 1;
        }
    }
    // 5. HELLO with an unknown ticket, and with a known id but wrong secret,
    // and a correctly signed HELLO that is older than the live one (stale)
    for k in 0..4u8 {
        let mut t = Ticket::random();
        let sid = 0xDEAD_0000_0000_0000 | k as u64;
        let mk = |t: &Ticket, sid: u64, time: u64| {
            let keys = t.session_keys(sid);
            let h = Header {
                kind: KIND_HELLO,
                echo: false,
                session_id: sid,
                seq: 1,
                r_ack: 0,
                r_sack: 0,
                t_tx: 1,
                t_echo: 0,
                t_held: 0,
            };
            let hello = Hello {
                proto: PROTO_VERSION,
                ticket_id: t.id,
                mac: [0; 6],
                build_hash: *b"M1PROBE\0",
                rom_sha1: [0; 20],
                client_time_ms: time,
            };
            build_hello(&h, &hello, &keys.c2s)
        };
        let _ = a.send_to(&mk(&t, sid, unix_ms()), server);
        rep.hello_unknown += 1;
        let real = match tickets {
            Some(v) => v[(k as usize) % rts.len()].clone(),
            None => Ticket::dev(dev_secret.as_bytes(), room, k % rts.len() as u8),
        };
        t.id = real.id; // known id, wrong secret
        let _ = a.send_to(&mk(&t, sid + 100, unix_ms()), server);
        rep.hello_bad_tag += 1;
        let _ = a.send_to(&mk(&real, sid + 200, 1_000), server);
        rep.hello_stale += 1;
    }
}
