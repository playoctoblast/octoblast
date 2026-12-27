//! SEY-6 (closes SEY-5 KI-4): process memory with every relay memory cap
//! reached at once, `--abuse off` (ruling 86) and `--spectate on`:
//!
//! - members (R-1d): 64 rooms x 8 seats (the lobby's global caps), every
//!   seat's automatic-L history full over 60 s, so the history budget
//!   (`hist_bytes_max`, 64 MiB) binds; R lanes holding real records up to
//!   `r_held_max` (48 MiB);
//! - the L path (R-1c): background-job inputs out up to `L_JOB_ROWS_MAX`
//!   rows, and the replay running on a worker thread over them;
//! - spectators (§5.8, §6): 5 watchable rooms whose stores take
//!   incompressible sets until the 16 MiB room caps and the 64 MiB relay cap
//!   both prune, and 32 spectator sessions each with 512 KiB queued.
//!
//! Real allocations everywhere (no claimed lengths). The resident set size
//! is read from `ps` after each stage and the peak from getrusage. Run it
//! alone (it allocates ~250 MB):
//!   cargo test --offline --lib relay::spect::mem_caps -- --ignored --nocapture --test-threads=1

use super::super::*;
use super::*;

const SECRET: &[u8] = b"sey6 memtest";

fn rss_kib() -> u64 {
    let pid = std::process::id().to_string();
    let o = std::process::Command::new("ps").args(["-o", "rss=", "-p", &pid]).output().expect("ps");
    String::from_utf8_lossy(&o.stdout).trim().parse().unwrap_or(0)
}

fn peak_kib() -> u64 {
    // SAFETY: `rusage` is plain integers, so all-zero is a valid value.
    let mut ru: libc::rusage = unsafe { std::mem::zeroed() };
    // SAFETY: getrusage writes into the struct we pass (valid, exclusive, properly sized) and nothing else.
    unsafe { libc::getrusage(libc::RUSAGE_SELF, &mut ru) };
    let v = ru.ru_maxrss as u64;
    if cfg!(target_os = "macos") { v / 1024 } else { v }
}

fn mib(k: u64) -> f64 {
    k as f64 / 1024.0
}

fn insert_session(r: &mut Relay, room: u32, slot: u8, sid: u64, name: &str) {
    let t = Ticket::dev(SECRET, name, slot);
    let keys = t.session_keys(sid);
    let link = Link::new(r.cfg.link.clone(), sid, keys.s2c, keys.c2s);
    let s = Session {
        id: sid,
        addr: "10.9.0.1:40000".parse().unwrap(),
        link,
        r_backlog: VecDeque::new(),
        r_backlog_bytes: 0,
        room,
        slot,
        role: if slot == 0 { role::PARENT } else { role::CHILD },
        ticket_id: t.id,
        path: PathState {
            validated: true,
            challenge: None,
            sent_us: 0,
            tries: 0,
            bytes_in: 0,
            bytes_out: 0,
            prev_addr: None,
        },
        stalled: false,
        items: Vec::new(),
        violations: 0,
        ds: None,
        ds_drain: None,
        hist: VecDeque::new(),
        hist_prev: Vec::new(),
    };
    r.sessions.insert(sid, s);
    if let Some(rm) = r.rooms.get_mut(&room) {
        rm.slot_session[slot as usize] = Some(sid);
    }
}

#[test]
#[ignore]
fn all_caps_at_once_stay_under_memory_max() {
    let mut cfg = RelayConfig::dedicated();
    cfg.l_policy = LPolicy::auto(9);
    cfg.spectate = true;
    let mut lc = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
    let mut vc = crate::voice::hub::HubConfig::default();
    crate::abuse::permissive(&mut lc, &mut cfg, &mut vc);
    assert!(crate::abuse::is_permissive(&lc, &cfg, &vc), "--abuse off");
    let mut r = Relay::new_seeded(cfg, 1);
    let mut rows = Vec::new();
    let base = rss_kib();
    rows.push(("start (test process, empty relay)".to_string(), base));

    // ---- members: 64 rooms x 8 seats, full 60 s histories, R lanes up to r_held_max
    let t0 = 1_000_000u64;
    let step = 60_000_000 / HIST_MAX as u64;
    let mut rooms = Vec::new();
    for room in 0..lc.max_rooms as u32 {
        let name = format!("M{room}");
        let members: Vec<(Ticket, u8, u8)> = (0..8u8)
            .map(|s| (Ticket::dev(SECRET, &name, s), s, if s == 0 { role::PARENT } else { role::CHILD }))
            .collect();
        let id = r.open_room(t0, &name, &members, 3_600_000_000, true);
        rooms.push(id);
        for slot in 0..8u8 {
            let sid = (room as u64 + 1) << 20 | (slot as u64) << 12 | 1;
            insert_session(&mut r, id, slot, sid, &name);
            for seq in 1..=HIST_MAX as u32 + 64 {
                r.hist_push(t0 + seq as u64 * step, sid, seq);
            }
            // RTT samples as a real link has them (l_input skips rtt 0)
            for (i, e) in r.sessions.get_mut(&sid).unwrap().hist.iter_mut().enumerate() {
                e.2 = 15_000 + (i as u32 * 7_919) % 40_000;
            }
        }
    }
    let now = t0 + 61_000_000;
    // R lanes: real records (a WM reply with a 1,000-byte packet each), per
    // session up to its byte cap, until all sessions hold r_held_max
    let (held_max, per_max) = (r.cfg.r_held_max, r.cfg.r_backlog_max_bytes);
    let sids: Vec<u64> = r.sessions.keys().copied().collect();
    let mut held = 0usize;
    'fill: for sid in sids {
        let s = r.sessions.get_mut(&sid).unwrap();
        while s.r_backlog_bytes + 1_016 <= per_max {
            if held + 1_016 + R_REC_OVERHEAD > held_max {
                break 'fill;
            }
            let pkt = WmPacket { dest: 0xFFFE, port: 15, prio: 1, data: vec![sid as u8; 1_000] };
            let rec = Record::WmReply(WmReply { bss_epoch: 1, assoc_epoch: 1, round: 1, aid: 1, pkts: vec![pkt] });
            s.r_backlog.push_back(Backlogged { rec, tag: 0, sparse: false, origin: 0, len: 1_016 });
            s.r_backlog_bytes += 1_016;
            held += 1_016 + R_REC_OVERHEAD;
        }
    }
    r.r_held_check(now);
    let hist = r.hist_bytes();
    let held_now: usize = r.sessions.values().map(Relay::r_held_of).sum();
    assert!(hist <= r.cfg.hist_bytes_max + HIST_MAX * HIST_ENTRY_BYTES, "hist {hist}");
    assert!(r.counters.mem.hist_refused > 0, "the history budget binds");
    assert!(held_now <= r.cfg.r_held_max && held_now + 2 * (1_016 + R_REC_OVERHEAD) > r.cfg.r_held_max, "held {held_now}");
    rows.push((format!("+ members: histories {:.1} MiB (cap 64), R lanes {:.1} MiB (cap 48)", hist as f64 / 1048576.0, held_now as f64 / 1048576.0), rss_kib()));

    // ---- L path: job inputs out up to L_JOB_ROWS_MAX rows, the replay on a worker
    let mut jobs = Vec::new();
    let mut job_rows = 0usize;
    for &id in &rooms {
        let members = r.room_members_for_l(id);
        let input = r.l_input(id, &members, 60.0, false);
        let n: usize = input.series.iter().map(|s| s.len()).sum();
        if job_rows > 0 && job_rows + n > r.cfg.l_job_rows_max {
            break;
        }
        job_rows += n;
        jobs.push(input);
    }
    assert!(job_rows * 10 >= r.cfg.l_job_rows_max * 9, "job rows {job_rows}");
    rows.push((format!("+ L job inputs out: {} jobs, {} rows (cap {})", jobs.len(), job_rows, r.cfg.l_job_rows_max), rss_kib()));
    let replay_max = r.cfg.l_replay_rows_max;
    let jobs = std::sync::Arc::new(jobs);
    let worker = {
        let jobs = jobs.clone();
        std::thread::spawn(move || {
            let mut ls = Vec::new();
            for j in jobs.iter() {
                ls.push(compute_l_explained_max(j, 2, 9, replay_max).0);
            }
            ls
        })
    };

    // ---- spectators: 5 watchable rooms, stores at the room and relay caps
    let watch = [7u8; 8];
    let mut x = 0x9E37_79B9_7F4A_7C15u64;
    for (k, &id) in rooms.iter().take(5).enumerate() {
        assert!(r.set_spect(id, watch, 0));
        let d = DsOpen {
            ds_epoch: 100 + k as u32, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0xFF, data_len: 32, l: 2,
            flags: 0, k: 0, j: 2,
        };
        r.spect_ds_open(now, id, &d, 0xFF, 2);
        // 1.25 x the room cap of incompressible sets (random bytes: SPLR's worst, ~263 B per 8-seat set)
        let mut n = 0u32;
        let mut t = now;
        loop {
            let data: Vec<u8> = (0..256)
                .map(|_| {
                    x ^= x << 13;
                    x ^= x >> 7;
                    x ^= x << 17;
                    x as u8
                })
                .collect();
            let Relay { spect, .. } = &mut r;
            let room = spect.rooms.get_mut(&id).unwrap();
            let st = room.open_store_mut().unwrap();
            let added = st.add_set(n, 0xFF, &data, t, &mut spect.counters);
            room.bytes += added;
            spect.store_bytes += added;
            r.spect_bound(id);
            n += 1;
            t += crate::FRAME_US;
            if n as usize * 263 > r.spect.room_max / 4 * 5 {
                break;
            }
        }
    }
    let store = r.spect.store_bytes;
    let room_bytes: Vec<usize> = r.spect.rooms.values().map(|x| x.bytes).collect();
    assert!(store <= r.spect.relay_max, "store {store}");
    assert!(store + (1 << 20) > r.spect.relay_max, "the relay cap is reached: {store}");
    assert!(room_bytes.iter().all(|b| *b <= r.spect.room_max), "rooms {room_bytes:?}");
    assert!(r.spect.counters.chunks_pruned > 0);
    rows.push((
        format!("+ spectator stores: {:.1} MiB in 5 rooms (caps 16 / 64), {} chunks pruned", store as f64 / 1048576.0, r.spect.counters.chunks_pruned),
        rss_kib(),
    ));
    // 32 spectator sessions, each with SPECT_QUEUE_CAP of real records queued
    for i in 0..SPECT_PER_SERVER as u64 {
        let sid = 0x5000_0000 + i;
        let t = Ticket::dev(SECRET, "S", (i % 8) as u8);
        let keys = t.session_keys(sid);
        let mut s = SpectSession {
            id: sid,
            addr: "10.9.0.2:40000".parse().unwrap(),
            link: Link::new(r.cfg.link.clone(), sid, keys.s2c, keys.c2s),
            path: PathState { validated: true, challenge: None, sent_us: 0, tries: 0, bytes_in: 0, bytes_out: 0, prev_addr: None },
            room: rooms[(i % 5) as usize],
            spect: (i / 5) as u8,
            ticket_id: t.id,
            state: SState::Stream { serial: 1, next: 0, live: false },
            backlog: VecDeque::new(),
            backlog_bytes: 0,
            req_side: BTreeMap::new(),
            items: Vec::new(),
            bucket: (0.0, 0),
            rejoin: None,
            rejoin_from: None,
            rtt_due: 0,
        };
        // full-size SPEC_SETS records as the fan-out queues them (encode_body, then shrink_to_fit)
        let rec = SpectRecord::Sets(SpecSets {
            ds_epoch: 1, first_n: 0, count: 600, flags: 0, codec: CODEC_SPLR1, t_us: 0, live_n: 599, data: vec![i as u8; SETS_DATA_MAX],
        });
        while s.backlog_bytes + SETS_HEAD + SETS_DATA_MAX <= SPECT_QUEUE_CAP {
            let mut body = rec.encode_body();
            body.shrink_to_fit();
            s.backlog_bytes += body.len();
            s.backlog.push_back((srt::SPEC_SETS, body));
        }
        r.spect.sessions.insert(sid, s);
    }
    let queued: usize = r.spect.sessions.values().map(|s| s.backlog_bytes).sum();
    rows.push((format!("+ 32 spectators x {:.0} KiB queued ({:.1} MiB)", (queued / 32) as f64 / 1024.0, queued as f64 / 1048576.0), rss_kib()));
    let ls = worker.join().unwrap();
    assert!(ls.iter().all(|l| (2..=9).contains(l)));
    rows.push(("after the L replay finished".into(), rss_kib()));
    let peak = peak_kib();
    println!("SEY6_MEM stage | RSS MiB");
    for (what, k) in &rows {
        println!("SEY6_MEM {what} | {:.1}", mib(*k));
    }
    println!("SEY6_MEM peak (getrusage ru_maxrss) | {:.1}", mib(peak));
    println!("SEY6_MEM growth over the start | {:.1}", mib(peak.saturating_sub(base)));
    assert!(mib(peak) < 300.0, "peak {:.1} MiB must stay under MemoryMax 300M", mib(peak));
}

/// Ruling 86: `--abuse off` changes none of the spectator bounds, and the
/// store caps prune with it exactly as with `--abuse on` (fast version of
/// the test above, real SPLR store, caps scaled down).
#[test]
fn spectator_caps_hold_with_abuse_off() {
    for permissive in [false, true] {
        let mut cfg = RelayConfig::dedicated();
        cfg.spectate = true;
        let mut lc = crate::lobby::LobbyConfig::new(mode::DEDICATED, "10.0.0.1".into());
        let mut vc = crate::voice::hub::HubConfig::default();
        if permissive {
            crate::abuse::permissive(&mut lc, &mut cfg, &mut vc);
        }
        let mut r = Relay::new_seeded(cfg, 1);
        assert_eq!((r.spect.room_max, r.spect.relay_max), (STORE_ROOM_MAX, STORE_RELAY_MAX));
        assert_eq!((r.spect.room_max, r.spect.relay_max), (16 << 20, 64 << 20));
        r.spect_store_caps(256 << 10, 640 << 10);
        let mut x = 7u64;
        for k in 0..4u32 {
            let name = format!("C{k}");
            let members: Vec<(Ticket, u8, u8)> = (0..2u8).map(|s| (Ticket::dev(SECRET, &name, s), s, s.min(1))).collect();
            let id = r.open_room(1_000, &name, &members, 3_600_000_000, true);
            assert!(r.set_spect(id, [1; 8], 0));
            let d = DsOpen { ds_epoch: 9 + k, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0xFF, data_len: 32, l: 2, flags: 0, k: 0, j: 2 };
            r.spect_ds_open(2_000, id, &d, 0xFF, 2);
            for n in 0..4_000u32 {
                let data: Vec<u8> = (0..256).map(|_| { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x as u8 }).collect();
                let Relay { spect, .. } = &mut r;
                let room = spect.rooms.get_mut(&id).unwrap();
                let added = room.open_store_mut().unwrap().add_set(n, 0xFF, &data, 2_000 + n as u64 * 16_715, &mut spect.counters);
                room.bytes += added;
                spect.store_bytes += added;
                r.spect_bound(id);
                assert!(r.spect.store_bytes <= 640 << 10);
                assert!(r.spect.rooms.values().all(|x| x.bytes <= 256 << 10));
            }
        }
        assert!(r.spect.counters.chunks_pruned > 0, "permissive {permissive}");
        assert!(r.spect.store_bytes > 400 << 10, "the relay cap is reached");
    }
}

/// Breakdown of the spectator store's resident cost (run alone, like the
/// test above): `fill` x the room cap of incompressible sets into each of
/// `rooms` rooms, RSS after each.
#[test]
#[ignore]
fn store_resident_cost_breakdown() {
    for (rooms_n, fill) in [(4usize, 0.98f64), (5, 1.25)] {
        let mut cfg = RelayConfig::dedicated();
        cfg.spectate = true;
        let mut r = Relay::new_seeded(cfg, 1);
        let before = rss_kib();
        let mut x = 0x9E37_79B9_7F4A_7C15u64;
        let mut pushed = 0usize;
        for k in 0..rooms_n as u32 {
            let name = format!("B{k}");
            let members: Vec<(Ticket, u8, u8)> = (0..2u8).map(|s| (Ticket::dev(SECRET, &name, s), s, s.min(1))).collect();
            let id = r.open_room(1_000, &name, &members, 3_600_000_000, true);
            assert!(r.set_spect(id, [1; 8], 0));
            let d = DsOpen { ds_epoch: 9 + k, bss_epoch: 1, port: 15, aid: 0, aid_bitmap: 0xFF, data_len: 32, l: 2, flags: 0, k: 0, j: 2 };
            r.spect_ds_open(2_000, id, &d, 0xFF, 2);
            let mut n = 0u32;
            let more = |r: &Relay, n: u32| {
                if fill > 1.0 {
                    (n as usize) * 263 < (r.spect.room_max as f64 * fill) as usize
                } else {
                    (r.spect.rooms[&id].bytes as f64) < r.spect.room_max as f64 * fill
                }
            };
            while more(&r, n) {
                let data: Vec<u8> = (0..256).map(|_| { x ^= x << 13; x ^= x >> 7; x ^= x << 17; x as u8 }).collect();
                let Relay { spect, .. } = &mut r;
                let room = spect.rooms.get_mut(&id).unwrap();
                let added = room.open_store_mut().unwrap().add_set(n, 0xFF, &data, 2_000 + n as u64 * 16_715, &mut spect.counters);
                room.bytes += added;
                spect.store_bytes += added;
                pushed += added;
                r.spect_bound(id);
                n += 1;
            }
        }
        let items: usize = r.spect.rooms.values().flat_map(|x| x.sessions.iter()).map(|s| s.items.len()).sum();
        let caps: usize = r.spect.rooms.values().flat_map(|x| x.sessions.iter()).map(|s| s.items.capacity()).sum();
        println!(
            "SEY6_STORE rooms={rooms_n} fill={fill} counted={:.1} MiB pushed={:.1} MiB items={items} deque_cap={caps} item_size={} rss_delta={:.1} MiB pruned={}",
            r.spect.store_bytes as f64 / 1048576.0,
            pushed as f64 / 1048576.0,
            std::mem::size_of::<Item>(),
            mib(rss_kib().saturating_sub(before)),
            r.spect.counters.chunks_pruned
        );
        drop(r);
        println!("SEY6_STORE after drop rss={:.1} MiB", mib(rss_kib()));
    }
}
