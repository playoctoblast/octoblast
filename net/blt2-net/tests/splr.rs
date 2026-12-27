//! SEY-6: SPLR v1 against the 13 golden vectors (SEY_PROTOCOL appendix
//! A.1-A.3, byte for byte), round trips under property tests, and the
//! decoder under hostile input (proptest; cargo-fuzz is not vendored).
//! The C++ twin (`app20/spect`) reads the same vector file.

use blt2_net::splr::*;
use proptest::collection::vec;
use proptest::prelude::*;

const VECTORS: &str = include_str!("golden/splr_v1_vectors.txt");

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn decode_all(enc: &[u8], count: usize) -> Result<Vec<Set>, DecError> {
    let mut out = Vec::new();
    Decoder::new().decode(enc, count, &mut out)?;
    Ok(out)
}

#[test]
fn thirteen_golden_vectors_byte_exact() {
    let vs = parse_vectors(VECTORS).unwrap();
    let names: Vec<&str> = vs.iter().map(|v| v.name.as_str()).collect();
    assert_eq!(
        names,
        [
            "first_set_two_seats",
            "keys_change",
            "idle_run_130",
            "lcg_steps",
            "k1_drop_and_return",
            "epoch_and_gap",
            "data_len_change",
            "data_len_100",
            "rng_not_mirrored",
            "empty_set",
            "eight_seats_pen",
            "rng_steps_normal_path",
            "idle_run_batched_6",
        ]
    );
    for v in &vs {
        assert_eq!(v.sets.len(), v.count, "{}", v.name);
        assert_eq!(hex(&canon_sha256(&v.sets)), v.sha256, "{}: input hash", v.name);
        // the relay's encoder, with the vector's batching
        let (enc, _) = encode_stream(&v.sets, v.batch).unwrap();
        assert_eq!(hex(&enc), hex(&v.encoded), "{}: encode", v.name);
        // the strict decoder, one record of `count` sets
        let dec = decode_all(&v.encoded, v.count).unwrap_or_else(|e| panic!("{}: decode {e:?}", v.name));
        assert_eq!(hex(&canon_sha256(&dec)), v.sha256, "{}: decode", v.name);
        assert_eq!(dec, v.sets, "{}", v.name);
        if let Some(single) = &v.single_batch {
            let (one, _) = encode_stream(&v.sets, 0).unwrap();
            assert_eq!(hex(&one), hex(single), "{}: single batch", v.name);
            assert_eq!(decode_all(single, v.count).unwrap(), v.sets);
        }
        // every truncation of a vector is refused, never a panic
        for cut in 0..v.encoded.len() {
            assert!(decode_all(&v.encoded[..cut], v.count).is_err(), "{}: cut {cut}", v.name);
        }
    }
}

#[test]
fn rv1_vector_takes_the_normal_rng_step_path() {
    // RV-1: flag RNG with k in 1..253 on a non-idle set (bytes 10 02, 18 02 03, 10 fd)
    let v = parse_vectors(VECTORS).unwrap().into_iter().find(|v| v.name == "rng_steps_normal_path").unwrap();
    let e = &v.encoded;
    assert_eq!(e[20..25], [0x10, 0x02, 0x02, 0x80, 0x02]);
    assert_eq!(e[26..29], [0x20, 0x01, 0x01]);
    assert_eq!(e[29..33], [0x18, 0x02, 0x03, 0x00]);
    assert_eq!(e[33..35], [0x10, 0xfd]);
}

#[test]
fn batched_vector_decodes_batch_by_batch() {
    // A.3: the relay's batches as separate SPEC_SETS records of one chunk
    let v = parse_vectors(VECTORS).unwrap().into_iter().find(|v| v.name == "idle_run_batched_6").unwrap();
    let (enc, cuts) = encode_stream(&v.sets, 6).unwrap();
    assert_eq!(cuts, vec![23, 26]);
    let mut d = Decoder::new();
    let mut got = Vec::new();
    d.decode(&enc[..23], 6, &mut got).unwrap();
    d.decode(&enc[23..26], 6, &mut got).unwrap();
    d.decode(&enc[26..], 2, &mut got).unwrap();
    assert_eq!(got, v.sets);
}

/// A stream shaped like the game's: `seats` 32-byte records with a key
/// word, a mostly constant RNG word that steps or jumps, seat drops, gaps.
fn game_stream() -> impl Strategy<Value = Vec<Set>> {
    (1usize..=8, any::<u32>(), vec((0u8..100, any::<u16>(), 0u8..8, any::<u32>()), 1..700)).prop_map(|(seats, rng0, ops)| {
        let mut rng = rng0;
        let mut n = 0u32;
        let mut epoch = 1u32;
        let full: u16 = ((1u32 << seats) - 1) as u16;
        let mut bitmap = full;
        let mut recs: Vec<[u8; 32]> = (0..8).map(|a| {
            let mut r = [0u8; 32];
            r[6] = 3;
            r[10] = 9;
            r[11] = if a == 0 { 0xFF } else { 0 };
            r
        }).collect();
        let mut out = Vec::new();
        for (op, keys, seat, w) in ops {
            match op {
                0..=59 => {}
                60..=74 => recs[seat as usize][8..10].copy_from_slice(&keys.to_le_bytes()),
                75..=84 => {
                    for _ in 0..(w % 300) {
                        rng = blt2_net::splr::lcg(rng);
                    }
                }
                85..=87 => rng = w,
                88..=90 => bitmap = (bitmap ^ (1 << (seat % seats as u8))) | 1,
                91..=93 => n = n.wrapping_add(w % 5),
                94 => epoch = epoch.wrapping_add(1),
                95..=96 => recs[seat as usize][(w % 32) as usize] = keys as u8,
                _ => recs[seat as usize][12..16].copy_from_slice(&w.to_le_bytes()), // not mirrored
            }
            if op < 97 {
                for r in recs.iter_mut() {
                    r[12..16].copy_from_slice(&rng.to_le_bytes());
                }
            }
            let mut data = Vec::new();
            for (a, r) in recs.iter().enumerate() {
                if bitmap >> a & 1 != 0 {
                    data.extend_from_slice(r);
                }
            }
            out.push(Set { epoch, n, bitmap, data_len: 32, data });
            n = n.wrapping_add(1);
        }
        out
    })
}

/// Any well-formed sets: any bitmap, any data_len (one per stream or
/// changing), any bytes.
fn any_stream() -> impl Strategy<Value = Vec<Set>> {
    vec((any::<u32>(), any::<u32>(), 0u16..=0xFF, prop_oneof![Just(32u16), 0u16..=70, 0u16..=508], any::<u64>()), 1..80).prop_map(|v| {
        v.into_iter()
            .map(|(e, n, b, dl, seed)| {
                let seats = b.count_ones() as usize;
                let dl = if seats * dl as usize > 508 { (508 / seats.max(1)) as u16 } else { dl };
                let mut x = seed;
                let data = (0..seats * dl as usize)
                    .map(|_| {
                        x = x.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
                        if (x >> 40) & 3 == 0 { (x >> 56) as u8 } else { 0 }
                    })
                    .collect();
                Set { epoch: e % 3, n: if e % 5 == 0 { n } else { n % 7 }, bitmap: b, data_len: dl, data }
            })
            .collect::<Vec<Set>>()
    })
    .prop_map(|mut v| {
        // the relay never repeats a set (dn = 0 has no form: EncError::Repeat)
        v.dedup_by(|b, a| a.epoch == b.epoch && a.n == b.n);
        v
    })
}

/// Encode with the relay's batch rule (close at 448 bytes or after `per`
/// sets) and decode record by record; returns (decoded, worst set size).
fn batched_round_trip(sets: &[Set], per: usize) -> (Vec<Set>, usize) {
    let mut e = Encoder::new();
    let mut d = Decoder::new();
    let mut got = Vec::new();
    let mut buf = Vec::new();
    let mut cnt = 0usize;
    let mut worst = 0usize;
    for (i, s) in sets.iter().enumerate() {
        let before = buf.len();
        e.push(s.epoch, s.n, s.bitmap, s.data_len, &s.data, &mut buf).unwrap();
        worst = worst.max(buf.len() - before);
        cnt += 1;
        if cnt == per || buf.len() + e.pending_len() >= 448 || i + 1 == sets.len() {
            e.flush(&mut buf);
            assert!(buf.len() <= 448 + SET_ENC_MAX, "batch {} bytes", buf.len());
            d.decode(&buf, cnt, &mut got).unwrap();
            buf.clear();
            cnt = 0;
        }
    }
    (got, worst)
}

proptest! {
    #![proptest_config(ProptestConfig { cases: 512, .. ProptestConfig::default() })]

    #[test]
    fn game_streams_round_trip(sets in game_stream(), per in 1usize..40) {
        let sets: Vec<Set> = sets.into_iter().take(600).collect();
        let (enc, _) = encode_stream(&sets, 0).unwrap();
        prop_assert_eq!(&decode_all(&enc, sets.len()).unwrap(), &sets);
        let (got, worst) = batched_round_trip(&sets, per);
        prop_assert_eq!(&got, &sets);
        prop_assert!(worst <= SET_ENC_MAX);
    }

    #[test]
    fn any_sets_round_trip(sets in any_stream(), per in 1usize..10) {
        let (enc, _) = encode_stream(&sets, 0).unwrap();
        prop_assert_eq!(&decode_all(&enc, sets.len()).unwrap(), &sets);
        let (got, worst) = batched_round_trip(&sets, per);
        prop_assert_eq!(&got, &sets);
        prop_assert!(worst <= SET_ENC_MAX);
    }

    /// Hostile bytes: never a panic; an accepted input re-encodes to sets
    /// that decode to the same sets (the decoder's output is well formed).
    #[test]
    fn random_bytes_never_panic(data in vec(any::<u8>(), 0..1100), count in 1usize..=600) {
        let mut out = Vec::new();
        if Decoder::new().decode(&data, count, &mut out).is_ok() {
            prop_assert_eq!(out.len(), count);
            for s in &out {
                prop_assert!(s.bitmap <= 0xFF && s.data.len() == s.bitmap.count_ones() as usize * s.data_len as usize);
                prop_assert!(s.data.len() <= REC_MAX);
            }
            let (enc, _) = encode_stream(&out, 0).unwrap();
            prop_assert_eq!(&decode_all(&enc, count).unwrap(), &out);
        }
    }

    /// Mutations of valid streams (flip, insert, delete, splice a byte):
    /// refused or decoded, never a panic, and the decoder never reads past
    /// the record.
    #[test]
    fn mutated_streams_never_panic(sets in game_stream(), muts in vec((any::<u16>(), any::<u8>(), 0u8..4), 1..6), extra in 0usize..3) {
        let sets: Vec<Set> = sets.into_iter().take(600).collect();
        let (mut enc, _) = encode_stream(&sets, 0).unwrap();
        for (at, b, kind) in muts {
            let i = at as usize % (enc.len() + 1);
            match kind {
                0 if i < enc.len() => enc[i] ^= b | 1,
                1 => enc.insert(i, b),
                2 if i < enc.len() => { enc.remove(i); }
                _ => enc.truncate(i),
            }
        }
        let count = (sets.len() + extra).clamp(1, 600);
        let mut out = Vec::new();
        let _ = Decoder::new().decode(&enc, count, &mut out);
        prop_assert!(out.len() <= count);
    }
}
