//! Property tests (stable Rust, proptest) for the B2W/2 decoder and the
//! relay state machine.

use blt2_net::dsseq::Sequencer;
use blt2_net::fuzzing::Harness;
use blt2_net::proto::wire::*;
use proptest::collection::vec;
use proptest::prelude::*;

fn arb_pkts() -> impl Strategy<Value = Vec<WmPacket>> {
    vec(
        (any::<u16>(), 0u8..16, 0u8..4, vec(any::<u8>(), 0..40)).prop_map(|(dest, port, prio, data)| WmPacket {
            dest,
            port,
            prio,
            data,
        }),
        0..6,
    )
}

fn arb_record() -> impl Strategy<Value = Record> {
    let slot = 0u8..8;
    let aid = 0u8..8;
    prop_oneof![
        Just(Record::Nop),
        (any::<u32>(), any::<u32>(), any::<u16>(), prop_oneof![0u8..8, Just(NO_SLOT)], any::<[u8; 6]>(), any::<[u8; 24]>())
            .prop_map(|(b, a, r, c, mac, ssid)| Record::AssocReq(AssocReq {
                bss_epoch: b,
                assoc_epoch: a,
                req_id: r,
                child_slot: c,
                mac,
                ssid
            })),
        (any::<u32>(), any::<u32>(), any::<u16>(), slot.clone(), 0u8..8, aid.clone(), 0u16..513, 0u16..513).prop_map(
            |(b, a, r, c, res, aid, pm, cm)| Record::AssocResp(AssocResp {
                bss_epoch: b,
                assoc_epoch: a,
                req_id: r,
                child_slot: c,
                result: res,
                aid,
                parent_max: pm,
                child_max: cm
            })
        ),
        (any::<u32>(), any::<u32>(), aid.clone(), 0u8..4, any::<u16>(), prop_oneof![0u8..8, Just(NO_SLOT)]).prop_map(
            |(b, a, aid, o, r, c)| Record::Disassoc(Disassoc {
                bss_epoch: b,
                assoc_epoch: a,
                aid,
                origin: o,
                reason: r,
                child_slot: c
            })
        ),
        (any::<u32>(), 1u8..8, any::<bool>(), 0u8..8, 0u16..513, 0u16..513, any::<[u8; 6]>()).prop_map(
            |(b, st, e, me, pm, cm, mac)| Record::ParentState(ParentState {
                bss_epoch: b,
                state: st,
                entry_open: e,
                max_entry: me,
                parent_max: pm,
                child_max: cm,
                mac
            })
        ),
        (slot.clone(), prop_oneof![0u8..8, Just(NO_AID)], 1u8..6, any::<u8>(), any::<u16>(), any::<u32>()).prop_map(
            |(s, a, e, r, ms, ae)| Record::MemberEvent(MemberEvent {
                slot: s,
                aid: a,
                event: e,
                reason: r,
                silent_ms: ms,
                assoc_epoch: ae
            })
        ),
        (any::<u32>(), any::<u32>(), any::<u32>(), arb_pkts()).prop_map(|(b, a, r, pkts)| Record::WmRound(WmRound {
            bss_epoch: b,
            assoc_epoch: a,
            round: r,
            flags: 0,
            pkts
        })),
        (any::<u32>(), any::<u32>(), any::<u32>(), aid.clone(), arb_pkts()).prop_map(|(b, a, r, aid, pkts)| {
            Record::WmReply(WmReply {
                bss_epoch: b,
                assoc_epoch: a,
                round: r,
                aid,
                pkts,
            })
        }),
        (any::<u32>(), any::<u32>(), 0u8..16, aid.clone(), 0u16..256, 1u16..64, 0u8..17, 0u8..=ds_open_flags::KNOWN, any::<u32>(), any::<u32>())
            .prop_filter_map("ds sizes", |(e, b, p, aid, bm, dl, l, flags, k, j)| {
                if ds_slots_ok(bm | (1 << aid), dl) {
                    Some(Record::DsOpen(DsOpen {
                        ds_epoch: e,
                        bss_epoch: b,
                        port: p,
                        aid,
                        aid_bitmap: bm,
                        data_len: dl,
                        l,
                        flags,
                        k,
                        j,
                    }))
                } else {
                    None
                }
            }),
        (any::<u32>(), aid.clone(), 0u8..8, proptest::option::of(any::<u32>())).prop_map(|(e, a, r, f)| Record::DsClose(DsClose {
            ds_epoch: e,
            aid: a,
            reason: r,
            final_n: f
        })),
        (any::<u16>(), 0u8..2, slot.clone(), 0u8..2, 1u8..9, any::<u32>(), any::<u32>()).prop_map(
            |(p, r, s, m, ms, t, f)| Record::Welcome(Welcome {
                proto: p,
                role: r,
                slot: s,
                mode: m,
                max_stations: ms,
                t_drop_ms: t,
                server_flags: f
            })
        ),
        (0u8..16).prop_map(|r| Record::Reject(Reject { reason: r })),
        (0u8..16).prop_map(|r| Record::Bye(Bye { reason: r })),
        (any::<u32>(), 0u32..1_000_000, 1u8..5, 1u16..65).prop_flat_map(|(e, i, c, dl)| {
            vec(any::<u8>(), c as usize * dl as usize).prop_map(move |data| {
                Record::DsInput(DsInput {
                    ds_epoch: e,
                    first_i: i,
                    count: c,
                    data_len: dl,
                    data,
                })
            })
        }),
        (any::<u32>(), any::<u32>(), 0u16..256, 1u16..64).prop_flat_map(|(e, n, bm, dl)| {
            let bm = if ds_slots_ok(bm, dl) { bm } else { 0 };
            vec(any::<u8>(), bm.count_ones() as usize * dl as usize).prop_map(move |data| {
                Record::DsSet(DsSet {
                    ds_epoch: e,
                    n,
                    recv_bitmap: bm,
                    data_len: dl,
                    data,
                })
            })
        }),
        (any::<u32>(), any::<u32>(), any::<u32>()).prop_map(|(e, n, s)| Record::DsAck(DsAck {
            ds_epoch: e,
            next: n,
            sack: s
        })),
        (any::<u32>(), any::<u32>(), 0u8..4, vec(any::<u8>(), 0..65), vec(any::<u8>(), 0..129)).prop_map(
            |(b, v, f, p, g)| Record::Beacon(Beacon {
                bss_epoch: b,
                version: v,
                flags: f,
                pparam: p,
                ginfo: g
            })
        ),
        (any::<u32>(), any::<u32>(), any::<u32>(), vec((slot.clone(), aid.clone(), any::<u8>(), any::<u32>()), 0..9))
            .prop_map(|(a, b, c, e)| Record::Stats(Stats {
                rtt_us: a,
                rttvar_us: b,
                loss_ppm: c,
                entries: e
                    .into_iter()
                    .map(|(slot, aid, flags, rtt_us)| StatsEntry {
                        slot,
                        aid,
                        flags,
                        rtt_us
                    })
                    .collect()
            })),
        (any::<u32>(), any::<bool>()).prop_map(|(n, r)| Record::Echo(Echo { nonce: n, reply: r })),
        any::<[u8; 8]>().prop_map(Record::PathChallenge),
        any::<[u8; 8]>().prop_map(Record::PathResponse),
        (any::<u32>(), vec(any::<u8>(), 0..64), 1u8..=255).prop_map(|(b, mut bits, last)| {
            bits.push(last); // canonical: last byte non-zero, 1..=64 bytes
            Record::SackExt(SackExt { base: b, bits })
        }),
    ]
}

fn framed(rec: Record, rseq: u32) -> Framed {
    let r = if rec.lane() == Lane::R { Some(rseq) } else { None };
    Framed { rseq: r, rec }
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 4000, ..ProptestConfig::default() })]

    /// encode -> decode is the identity for every valid record mix.
    #[test]
    fn roundtrip(recs in vec((arb_record(), any::<u32>()), 0..6)) {
        let frames: Vec<Framed> = recs.into_iter().map(|(r, s)| framed(r, s)).collect();
        let payload = reencode_payload(&frames);
        prop_assume!(payload.len() <= MAX_PAYLOAD);
        let back = parse_records(&payload).unwrap();
        prop_assert_eq!(back, frames);
    }

    /// The decoder never panics and is canonical on whatever it accepts.
    #[test]
    fn decoder_total_and_canonical(bytes in vec(any::<u8>(), 0..1300)) {
        let _ = Header::decode(&bytes);
        let _ = Hello::decode(&bytes);
        if let Ok(f) = parse_records(&bytes) {
            prop_assert_eq!(reencode_payload(&f), bytes);
        }
    }

    /// Small mutations of valid encodings are either rejected or decode to
    /// something that re-encodes to exactly the mutated bytes.
    #[test]
    fn mutations(recs in vec((arb_record(), any::<u32>()), 1..4), flips in vec((any::<usize>(), any::<u8>()), 1..6)) {
        let frames: Vec<Framed> = recs.into_iter().map(|(r, s)| framed(r, s)).collect();
        let mut p = reencode_payload(&frames);
        prop_assume!(!p.is_empty());
        for (pos, x) in flips {
            let n = p.len();
            p[pos % n] ^= x;
        }
        if let Ok(f) = parse_records(&p) {
            prop_assert_eq!(reencode_payload(&f), p);
        }
    }

    /// The relay survives arbitrary programs of authenticated and
    /// unauthenticated traffic (no panic, no overflow, invariants hold).
    #[test]
    fn relay_programs(prog in vec(any::<u8>(), 0..600), seed in any::<u64>()) {
        let mut h = Harness::new(seed);
        h.run(&prog);
    }

    /// Sequencer: arbitrary input interleavings never produce a set that
    /// violates I1-I3, and whatever is composed is identical regardless of
    /// arrival order.
    #[test]
    fn sequencer_order_independent(order in Just((0..40u32).collect::<Vec<_>>()).prop_shuffle(), l in 2u32..6) {
        let n_st = 4u8;
        let input = |a: u8, i: u64| { let mut v = vec![a; 16]; v[1..9].copy_from_slice(&i.to_le_bytes()); v };
        let (mut s1, _) = Sequencer::open(l, 0x0F, 16, &[0, 1, 2, 3], true);
        let mut out1 = Vec::new();
        for i in 0..10u64 { for a in 0..n_st { out1.extend(s1.add_inputs(a, i, &[&input(a, i)]).unwrap()); } }
        // causally valid shuffled arrival: input i of a station may arrive
        // only after set K+i exists; feed in shuffled order, deferring
        // inputs that are not yet causally possible.
        let (mut s2, _) = Sequencer::open(l, 0x0F, 16, &[0, 1, 2, 3], true);
        let mut pending: Vec<(u8, u64)> = order.iter().map(|&x| ((x % 4) as u8, (x / 4) as u64)).collect();
        let mut out2 = Vec::new();
        let mut guard = 0;
        while !pending.is_empty() && guard < 10_000 {
            guard += 1;
            let (a, i) = pending.remove(0);
            if i >= s2.next_n() { pending.push((a, i)); continue; }
            out2.extend(s2.add_inputs(a, i, &[&input(a, i)]).unwrap());
        }
        prop_assert!(pending.is_empty());
        prop_assert_eq!(s2.asserts.total(), 0);
        let h1: Vec<u64> = out1.iter().map(|s| s.hash).collect();
        let h2: Vec<u64> = out2.iter().map(|s| s.hash).collect();
        prop_assert_eq!(h1, h2);
    }
}
