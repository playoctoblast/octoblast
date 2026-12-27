//! SEY-6 evidence: SPLR v1 on a real set stream.
//!
//!   cargo run --offline --example splr_stream -- IN.sets OUT.stream
//!
//! IN.sets is a `tools/sey6/trace2sets.py` file (a layer-C trace's composed sets; ROM-derived, so it and OUT.stream
//! stay in a build folder, never in git). The sets go through the relay's real session store
//! (`relay::spect::store_batches`: 600-set chunks, the 100 ms batch close at a 16,715 us frame clock, the 448-byte
//! soft max, gaps, the session encoder), every batch is decoded again by the Rust decoder (reset at each chunk
//! start) and compared with the input, set by set; one-chunk encodings are decoded too. OUT.stream holds the
//! batches for the C++ decoder (`splr_tests stream OUT.stream`), which must print the same SHA-256.
//! Stream file: "SPLRS1\0\0", per batch u16 count | u8 flags | u32 first_n | u16 len | data.

use blt2_net::spect::store_batches;
use blt2_net::spect_codec::Splr1;
use blt2_net::spect_wire::sets_flags;
use blt2_net::splr::*;

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 3 {
        eprintln!("usage: splr_stream IN.sets OUT.stream");
        std::process::exit(2);
    }
    let raw = std::fs::read(&a[1]).expect("read IN.sets");
    assert!(raw.len() >= 8 && &raw[..8] == b"SETS1\0\0\0", "not a .sets file");
    let mut sets = Vec::new();
    let mut p = 8;
    while p + 13 <= raw.len() {
        let u32a = |i: usize| u32::from_le_bytes([raw[i], raw[i + 1], raw[i + 2], raw[i + 3]]);
        let (epoch, n) = (u32a(p), u32a(p + 4));
        let bitmap = u16::from_le_bytes([raw[p + 8], raw[p + 9]]);
        let dl = u16::from_le_bytes([raw[p + 10], raw[p + 11]]);
        let len = bitmap.count_ones() as usize * dl as usize;
        let data = raw[p + 13..p + 13 + len].to_vec();
        p += 13 + len;
        sets.push(Set { epoch, n, bitmap, data_len: dl, data });
    }
    assert_eq!(p, raw.len(), "trailing bytes");
    assert!(!sets.is_empty());
    let dl = sets[0].data_len;
    assert!(sets.iter().all(|s| s.data_len == dl && s.epoch == sets[0].epoch), "one session: one epoch, one data_len");
    let sha_in = canon_sha256(&sets);

    // the relay's store
    let input: Vec<(u32, u16, Vec<u8>, u64)> =
        sets.iter().map(|s| (s.n, s.bitmap, s.data.clone(), s.n as u64 * blt2_net::FRAME_US)).collect();
    let batches = store_batches(Box::<Splr1>::default(), sets[0].epoch, dl, &input);
    let mut out = b"SPLRS1\0\0".to_vec();
    let mut dec = Decoder::new();
    let mut chunk = None;
    let mut got: Vec<Set> = Vec::with_capacity(sets.len());
    let (mut bytes, mut max_rec, mut chunk_starts) = (0usize, 0usize, 0usize);
    for (first_n, count, flags, data) in &batches {
        let c = first_n / CHUNK_SETS;
        if flags & sets_flags::CHUNK_START != 0 || chunk != Some(c) {
            dec.reset();
        }
        chunk_starts += (flags & sets_flags::CHUNK_START != 0) as usize;
        chunk = Some(c);
        let from = got.len();
        dec.decode(data, *count as usize, &mut got).unwrap_or_else(|e| panic!("decode {e:?} at n {first_n}"));
        assert!(got[from..].iter().enumerate().all(|(i, s)| s.n == first_n + i as u32));
        assert!(data.len() <= blt2_net::spect_wire::SETS_DATA_MAX, "batch {} bytes", data.len());
        bytes += data.len();
        max_rec = max_rec.max(data.len());
        out.extend_from_slice(&count.to_le_bytes());
        out.push(*flags);
        out.extend_from_slice(&first_n.to_le_bytes());
        out.extend_from_slice(&(data.len() as u16).to_le_bytes());
        out.extend_from_slice(data);
    }
    let same = got == sets;
    let sha_dec = canon_sha256(&got);
    std::fs::write(&a[2], &out).expect("write OUT.stream");

    // one batch per chunk (the store's densest form; resets at chunk boundaries only)
    let mut one_bytes = 0usize;
    let mut one_ok = true;
    let mut i = 0;
    while i < sets.len() {
        let c = sets[i].n / CHUNK_SETS;
        let mut j = i;
        while j < sets.len() && sets[j].n / CHUNK_SETS == c {
            j += 1;
        }
        let (enc, _) = encode_stream(&sets[i..j], 0).expect("encode");
        one_bytes += enc.len();
        let mut d = Vec::new();
        one_ok &= Decoder::new().decode(&enc, j - i, &mut d).is_ok() && d[..] == sets[i..j];
        i = j;
    }
    let seats_max = sets.iter().map(|s| s.bitmap.count_ones()).max().unwrap_or(0);
    println!(
        "SPLR_STREAM sets={} seats_max={} records={} chunk_starts={} bytes={} bytes_per_set={:.3} max_record={} raw_payload={} \
         one_chunk_bytes={} sha256_in={} sha256_dec={} store_round_trip={} chunk_round_trip={}",
        sets.len(),
        seats_max,
        batches.len(),
        chunk_starts,
        bytes,
        bytes as f64 / sets.len() as f64,
        max_rec,
        sets.iter().map(|s| s.data.len()).sum::<usize>(),
        one_bytes,
        hex(&sha_in),
        hex(&sha_dec),
        if same { "IDENTICAL" } else { "DIFFERENT" },
        if one_ok { "IDENTICAL" } else { "DIFFERENT" },
    );
    if !same || !one_ok {
        std::process::exit(1);
    }
}
