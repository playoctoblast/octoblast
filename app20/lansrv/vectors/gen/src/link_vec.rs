//! link.txt: two transport links (A = relay side, B = runner side) exchanging over a lossy, reordering wire,
//! driven by a seeded scenario; every call and its result (net/blt2-net src/transport/link.rs).
//! Lines (L = A|B, ids number every datagram built, in build order):
//!   link <L> <session_id> <tx_key hex> <rx_key hex>
//!   queue <L> <now> <tag> <sparse 0|1> <origin> <framed record hex, rseq 0> -> <rseq>|full
//!   void <L> <tag> -> <count>
//!   build <L> <now> <force 0|1> <cap|-> <n> [<prio>:<key>:<origin>:<framed hex>]* -> <n> [<id>:<len>:<origin>:<hash64>]* | <unsent keys csv|->
//!   timers <L> <now>
//!   recv <L> <now> <id> -> ok|replay|badtag <newest 0|1> <echo_sent|-> <records> <hash64 of rtype|body ...>
//!   deadline <L> <now> -> <t|-> <wants_flush 0|1>
//!   stats <L> -> <name>=<value> ...

use blt2_net::proto::crypto::{LaneKey, DIR_C2S, DIR_S2C};
use blt2_net::proto::wire::*;
use blt2_net::rng::{hash64, Rng};
use blt2_net::transport::link::{prio, Link, LinkConfig, OutItem};

use crate::{hexs, Out};

fn rec_bytes(r: &Record) -> Vec<u8> {
    let mut w = Writer::new();
    w.u8(r.rtype());
    r.encode_body(&mut w);
    w.buf
}

fn random_r_record(rng: &mut Rng) -> (Record, bool) {
    match rng.below(4) {
        0 => (Record::Nop, false),
        1 | 2 => (
            Record::MemberEvent(MemberEvent {
                slot: rng.below(8) as u8,
                aid: rng.below(8) as u8,
                event: 1 + rng.below(5) as u8,
                reason: rng.below(3) as u8,
                silent_ms: rng.below(5000) as u16,
                assoc_epoch: rng.next_u32(),
            }),
            false,
        ),
        _ => (
            Record::DsOpen(DsOpen {
                ds_epoch: 1 + rng.below(100) as u32,
                bss_epoch: 1 + rng.below(100) as u32,
                port: 15,
                aid: 1 + rng.below(7) as u8,
                aid_bitmap: 0x00FF,
                data_len: 32,
                l: 2 + rng.below(8) as u8,
                flags: 0,
                k: rng.below(1000) as u32,
                j: 0,
            }),
            true,
        ),
    }
}

fn random_item(rng: &mut Rng, key: u64) -> OutItem {
    let k = if rng.chance(0.12) { 8 } else { 1 + rng.below(3) as u32 };
    let bm: u16 = ((1u32 << k) - 1) as u16;
    let mut data = vec![0u8; k as usize * 32];
    rng.fill(&mut data);
    let rec = Record::DsSet(DsSet { ds_epoch: 3, n: key as u32, recv_bitmap: bm, data_len: 32, data });
    let p = match rng.below(10) {
        0..=5 => prio::F,
        6..=8 => prio::U,
        _ => prio::REDUNDANT,
    };
    OutItem { bytes: encode_framed(None, &rec), prio: p, key, origin_us: if rng.chance(0.5) { 1 + rng.below(1_000_000) } else { 0 } }
}

fn stats_line(name: &str, l: &Link) -> String {
    let s = &l.stats;
    format!(
        "stats {} -> dgrams_tx={} bytes_tx={} dgrams_rx={} bytes_rx={} bad_tag={} replayed={} ack_only_tx={} budget_deferred={} \
         r_queued={} r_tx_first={} r_retx={} r_rto_events={} r_tlp={} r_rack_lost={} r_echo_lost={} r_rx={} r_rx_dup={} \
         r_rx_buffered={} r_rx_out_of_window={} r_delivered={} rx_seq_first={} rx_seq_highest={} rx_accepted={} \
         loss_ppm={} srtt={} rttvar={} rto={} pto={} r_unacked={} r_outstanding={} r_unacked_bytes={} r_in_next={}",
        name,
        s.dgrams_tx,
        s.bytes_tx,
        s.dgrams_rx,
        s.bytes_rx,
        s.bad_tag,
        s.replayed,
        s.ack_only_tx,
        s.budget_deferred,
        s.r_queued,
        s.r_tx_first,
        s.r_retx,
        s.r_rto_events,
        s.r_tlp,
        s.r_rack_lost,
        s.r_echo_lost,
        s.r_rx,
        s.r_rx_dup,
        s.r_rx_buffered,
        s.r_rx_out_of_window,
        s.r_delivered,
        s.rx_seq_first,
        s.rx_seq_highest,
        s.rx_accepted,
        s.rx_loss_ppm(),
        l.rtt.srtt_us(),
        l.rtt.rttvar_us(),
        l.rto_us(),
        l.pto_us(),
        l.r_unacked(),
        l.r_outstanding(),
        l.r_unacked_bytes(),
        l.r_in_next()
    )
}

struct Inflight {
    at: u64,
    to: usize,
    id: usize,
}

pub fn gen() -> Out {
    let mut o = Out::new("link", "transport/link.rs: two links over a lossy, reordering wire");
    for (seed, steps, loss) in [(1u64, 320usize, 0.15f64), (2, 200, 0.0), (3, 320, 0.35)] {
        o.line(&format!("# scenario seed {} steps {} loss {}", seed, steps, loss));
        let ka = [0x11u8; 32];
        let mut kb = [0x22u8; 32];
        kb[0] = seed as u8;
        let sid = 0x1000 + seed;
        let mut links = [
            // SEC-3: ka seals A -> B (direction byte c2s), kb seals B -> A (s2c)
            Link::new(LinkConfig::default(), sid, LaneKey::new(&ka, DIR_C2S), LaneKey::new(&kb, DIR_S2C)),
            Link::new(LinkConfig::default(), sid, LaneKey::new(&kb, DIR_S2C), LaneKey::new(&ka, DIR_C2S)),
        ];
        let names = ["A", "B"];
        o.line(&format!("link A {} {} {}", sid, hexs(&ka), hexs(&kb)));
        o.line(&format!("link B {} {} {}", sid, hexs(&kb), hexs(&ka)));
        let mut rng = Rng::new(seed);
        let mut now: u64 = 1_000;
        let mut dgrams: Vec<Vec<u8>> = Vec::new();
        let mut inflight: Vec<Inflight> = Vec::new();
        let mut key = 0u64;
        for _step in 0..steps {
            now += 1_000 + rng.below(19_000);
            let side = if rng.chance(0.6) { 0 } else { 1 };
            let op = rng.below(100);
            let l = &mut links[side];
            let n = names[side];
            if op < 30 {
                let (rec, sparse) = random_r_record(&mut rng);
                let tag = rng.below(4);
                let origin = if rng.chance(0.5) { now } else { 0 };
                let framed = encode_framed(Some(0), &rec);
                let r = l.queue_r(&rec, tag, sparse, origin);
                o.line(&format!(
                    "queue {} {} {} {} {} {} -> {}",
                    n,
                    now,
                    tag,
                    sparse as u8,
                    origin,
                    hexs(&framed),
                    match r {
                        Ok(s) => s.to_string(),
                        Err(_) => "full".into(),
                    }
                ));
            } else if op < 34 {
                let tag = rng.below(4);
                let c = l.void_r(|_, t| t == tag);
                o.line(&format!("void {} {} -> {}", n, tag, c));
            } else if op < 80 {
                let nit = rng.below(7) as usize;
                let items: Vec<OutItem> = (0..nit)
                    .map(|_| {
                        key += 1;
                        random_item(&mut rng, key)
                    })
                    .collect();
                let force = rng.chance(0.3);
                let cap = if rng.chance(0.15) { Some(200 + rng.below(1100) as usize) } else { None };
                let desc: Vec<String> =
                    items.iter().map(|i| format!("{}:{}:{}:{}", i.prio, i.key, i.origin_us, hexs(&i.bytes))).collect();
                let r = l.build(now, items, force, cap);
                let mut outs = Vec::new();
                for d in &r.datagrams {
                    let id = dgrams.len();
                    dgrams.push(d.bytes.clone());
                    outs.push(format!("{}:{}:{}:{}", id, d.bytes.len(), d.origin_us, hash64(&d.bytes)));
                    // the wire: lost, or delivered after 0..30 ms (reorders)
                    if !rng.chance(loss) {
                        inflight.push(Inflight { at: now + rng.below(30_000), to: 1 - side, id });
                    }
                }
                let unsent: Vec<String> = r.unsent_keys.iter().map(|k| k.to_string()).collect();
                o.line(&format!(
                    "build {} {} {} {} {}{}{} -> {}{}{} | {}",
                    n,
                    now,
                    force as u8,
                    cap.map_or("-".to_string(), |c| c.to_string()),
                    desc.len(),
                    if desc.is_empty() { "" } else { " " },
                    desc.join(" "),
                    r.datagrams.len(),
                    if outs.is_empty() { "" } else { " " },
                    outs.join(" "),
                    if unsent.is_empty() { "-".to_string() } else { unsent.join(",") }
                ));
            } else if op < 92 {
                l.on_timers(now);
                o.line(&format!("timers {} {}", n, now));
            } else {
                let d = l.next_deadline(now);
                o.line(&format!(
                    "deadline {} {} -> {} {}",
                    n,
                    now,
                    d.map_or("-".to_string(), |t| t.to_string()),
                    l.wants_flush(now) as u8
                ));
            }
            // deliver what is due, in arrival order (stable for equal times)
            inflight.sort_by_key(|f| f.at);
            while let Some(f) = inflight.first() {
                if f.at > now {
                    break;
                }
                let f = inflight.remove(0);
                let d = &dgrams[f.id];
                let to = &mut links[f.to];
                let h = Header::decode(d).expect("own datagram decodes");
                let res = to.receive(f.at, &h, d);
                let line = match res {
                    Ok(info) => {
                        let mut all = Vec::new();
                        let mut count = 0;
                        if h.kind == KIND_DATA {
                            for fr in parse_records(payload_of(&info.plain)).expect("own records parse") {
                                if let Some(s) = fr.rseq {
                                    for r in to.recv_r(f.at, s, fr.rec) {
                                        all.extend(rec_bytes(&r));
                                        count += 1;
                                    }
                                } else {
                                    all.extend(rec_bytes(&fr.rec));
                                    count += 1;
                                }
                            }
                        }
                        format!(
                            "ok {} {} {} {}",
                            info.newest as u8,
                            info.echo_sent_us.map_or("-".to_string(), |t| t.to_string()),
                            count,
                            hash64(&all)
                        )
                    }
                    Err(blt2_net::transport::link::RecvError::Replay) => "replay".into(),
                    Err(blt2_net::transport::link::RecvError::BadTag) => "badtag".into(),
                };
                o.line(&format!("recv {} {} {} -> {}", names[f.to], f.at, f.id, line));
                // a duplicate now and then (replay window)
                if rng.chance(0.03) {
                    let res = links[f.to].receive(f.at, &h, d);
                    o.line(&format!(
                        "recv {} {} {} -> {}",
                        names[f.to],
                        f.at,
                        f.id,
                        match res {
                            Ok(_) => "ok-dup".to_string(),
                            Err(blt2_net::transport::link::RecvError::Replay) => "replay".into(),
                            Err(_) => "badtag".into(),
                        }
                    ));
                }
            }
        }
        // raw build (tests/fuzz helper): one datagram with garbage records
        let raw = links[0].build_raw(now + 1, &[0xAA; 40]);
        let id = dgrams.len();
        dgrams.push(raw.clone());
        o.line(&format!("raw A {} 40 -> {}:{}:{}", now + 1, id, raw.len(), hash64(&raw)));
        o.line(&stats_line("A", &links[0]));
        o.line(&stats_line("B", &links[1]));
        o.line("end");
    }
    o
}
