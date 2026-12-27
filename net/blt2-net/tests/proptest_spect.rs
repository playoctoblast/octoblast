//! SEY-5: property tests for the spectator lane (stable Rust, proptest; the
//! same role as `proptest_codec.rs` for the members' wire; cargo-fuzz is not
//! needed).
//!
//! - the strict record decoder, the uplink / downlink frame parsers and the
//!   spectator HELLO decoder never panic, and whatever they accept
//!   re-encodes to the same bytes (canonical);
//! - well-formed records round-trip;
//! - a fuzzed spectator program against a running room never changes the
//!   players' datagram streams and keeps the relay's bounds.

use blt2_net::fuzzing_spect::SpectNet;
use blt2_net::probe::ProbeConfig;
use blt2_net::proto::wire::*;
use blt2_net::relay::RelayConfig;
use blt2_net::spect_wire::*;
use proptest::collection::vec;
use proptest::prelude::*;

fn arb_open() -> impl Strategy<Value = SpecOpen> {
    (any::<u32>(), any::<u32>(), 0u8..16, 1u8..17, 0u16..256, 1u16..64, 0u8..2, 0u8..3, 0u32..20, 0u8..2, any::<u32>()).prop_map(
        |(ds, bss, port, l, bm, dl, df, he, chunk, codec, live)| {
            let first_n = chunk * CHUNK_SETS;
            SpecOpen {
                ds_epoch: ds,
                bss_epoch: bss,
                port,
                l,
                aid_bitmap: bm | 1,
                data_len: dl,
                ds_flags: df,
                host_engine: he,
                spec_flags: if first_n > 0 { open_flags::RESUME } else { 0 },
                codec,
                first_n,
                live_n: live.max(first_n),
            }
        },
    )
}

fn arb_record() -> impl Strategy<Value = SpectRecord> {
    prop_oneof![
        (prop_oneof![Just(req_flags::FROM_START), Just(req_flags::NEXT_SESSION)], any::<u32>(), any::<u32>()).prop_map(|(f, e, n)| {
            let (e, n) = if f == req_flags::FROM_START { (e, if e == 0 { 0 } else { n }) } else { (0, 0) };
            SpectRecord::Req(SpecReq { flags: f, codecs: 1, resume_epoch: e, resume_n: n })
        }),
        arb_open().prop_map(SpectRecord::Open),
        (any::<u32>(), any::<u32>(), vec(any::<u8>(), SETUP_BYTES)).prop_map(|(e, n, b)| SpectRecord::Setup(SpecSetup { ds_epoch: e, at_n: n, block: b })),
        (any::<u32>(), 0u32..10_000, 1u16..601, 0u8..2, any::<u64>(), vec(any::<u8>(), 1..SETS_DATA_MAX)).prop_map(|(e, f, c, codec, t, d)| {
            let off = f % CHUNK_SETS;
            let c = (c as u32).min(CHUNK_SETS - off) as u16;
            let mut flags = 0;
            if off == 0 {
                flags |= sets_flags::CHUNK_START;
            }
            if (off + c as u32) % CHUNK_SETS == 0 {
                flags |= sets_flags::CHUNK_END;
            }
            SpectRecord::Sets(SpecSets { ds_epoch: e, first_n: f, count: c, flags, codec, t_us: t, live_n: f + c as u32, data: d })
        }),
        (any::<u32>(), any::<u32>(), 1u8..9, 1u8..8, 0u8..4, any::<u32>()).prop_map(|(e, n, k, aid, r, arg)| {
            let x = match k {
                ev::CLOSE => SpecEvent { ds_epoch: e, n, kind: k, aid: ev::NO_AID, reason: r, arg: 0 },
                ev::JOIN => SpecEvent { ds_epoch: e, n, kind: k, aid, reason: 0, arg },
                ev::LEFT => SpecEvent { ds_epoch: e, n, kind: k, aid, reason: r, arg: 0 },
                ev::K1 => SpecEvent { ds_epoch: e, n, kind: k, aid, reason: 0, arg: 0 },
                ev::HOST_STATUE | ev::PARENT_LOST => SpecEvent { ds_epoch: e, n, kind: k, aid: 0, reason: 0, arg: 0 },
                ev::ROOM_END => SpecEvent { ds_epoch: 0, n, kind: k, aid: ev::NO_AID, reason: 0, arg: 0 },
                _ => SpecEvent { ds_epoch: e, n, kind: ev::NO_HISTORY, aid: ev::NO_AID, reason: 0, arg: 0 },
            };
            SpectRecord::Event(x)
        }),
        (any::<u32>(), any::<u32>(), 1usize..3, any::<u8>(), vec(any::<u8>(), 2 * 8 * 36)).prop_map(|(e, n, nt, mask, raw)| {
            let tables = (0..nt)
                .map(|t| {
                    let m = mask | 1;
                    let mut entries = [([0u8; 6], [0u8; 30]); 8];
                    for a in 0..8 {
                        if m & (1 << a) != 0 {
                            let o = (t * 8 + a) * 36;
                            entries[a].0.copy_from_slice(&raw[o..o + 6]);
                            entries[a].1.copy_from_slice(&raw[o + 6..o + 36]);
                        }
                    }
                    AssocTable { bss_epoch: e.wrapping_add(t as u32), aid_mask: m, kind: if t == 0 { table_kind::MATCH } else { table_kind::LOBBY }, entries }
                })
                .collect();
            SpectRecord::Assoc(SpecAssoc { ds_epoch: e, at_n: n, tables })
        }),
    ]
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 2048, ..ProptestConfig::default() })]

    #[test]
    fn decoder_never_panics_and_is_canonical(t in 0x08u8..0x12, body in vec(any::<u8>(), 0..700)) {
        if let Ok(rec) = SpectRecord::decode_body(t, &body) {
            prop_assert_eq!(rec.rtype(), t);
            prop_assert_eq!(rec.encode_body(), body);
        }
    }

    #[test]
    fn well_formed_records_round_trip(rec in arb_record()) {
        let b = rec.encode_body();
        let back = SpectRecord::decode_body(rec.rtype(), &b);
        prop_assert_eq!(back.as_ref().ok(), Some(&rec), "{:?}", back);
    }

    #[test]
    fn frame_parsers_never_panic(payload in vec(any::<u8>(), 0..1200)) {
        let _ = parse_uplink(&payload);
        let _ = parse_downlink(&payload);
        let _ = decode_spect_hello(&payload);
        let _ = decode_spect_welcome(&payload);
    }

    #[test]
    fn framed_records_parse_downlink(recs in vec(arb_record(), 1..4)) {
        let mut p = Vec::new();
        let mut want = Vec::new();
        for (i, r) in recs.iter().enumerate() {
            if matches!(r, SpectRecord::Req(_)) {
                continue;
            }
            let f = frame_r(i as u32 + 1, r.rtype(), &r.encode_body());
            if p.len() + f.len() > MAX_PAYLOAD || f.len() > MAX_RECORD {
                continue;
            }
            p.extend_from_slice(&f);
            want.push(r.clone());
        }
        let got = parse_downlink(&p).unwrap();
        let got: Vec<SpectRecord> = got.into_iter().map(|f| match f.rec { Down::Spect(r) => r, other => panic!("{:?}", other) }).collect();
        prop_assert_eq!(got, want);
    }

    #[test]
    fn uplink_accepts_only_spec_req_from_the_new_types(t in 0x0Bu8..0x11, body in vec(any::<u8>(), 0..40)) {
        prop_assert!(parse_uplink(&frame_r(1, t, &body)).is_err());
    }
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 64, ..ProptestConfig::default() })]

    /// A fuzzed spectator program never changes what the players get.
    #[test]
    fn fuzzed_spectators_never_change_the_players_streams(prog in vec(any::<u8>(), 0..400)) {
        let cfg = ProbeConfig { stations: 4, lobby_secs: 1.0, run_secs: 8.0, seed: 21, ..Default::default() };
        let mut rc = RelayConfig::dedicated();
        rc.spectate = true;
        let mut net = SpectNet::new(&cfg, rc.clone(), true);
        let start = net.start_us();
        for i in 0..3u8 {
            net.add_spectator(i, SpectNet::from_start());
        }
        net.run_until(start + 3_000_000);
        net.fuzz(&prog);
        let end = net.now.max(start + 6_000_000);
        net.run_until(end);
        let mut base = SpectNet::new(&cfg, rc, true);
        base.run_until(end);
        prop_assert!(net.member_streams() == base.member_streams(), "players' streams changed by spectators");
        let k = net.relay.spect_counters();
        prop_assert!(k.hello_ok >= 3 && k.sets_records > 0, "{:?}", k);
        prop_assert!(base.member_tx_bytes() > 100_000);
    }
}
