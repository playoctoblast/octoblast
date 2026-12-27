//! rng.txt: the deterministic PRNG and the set hash (net/blt2-net src/rng.rs, dsseq::set_hash).
//! Lines:
//!   new <seed> <n> -> u64...          next_u64 x n
//!   derive <seed> <label> <n> -> u64...
//!   f64 <seed> <n> -> bits...         f64() as IEEE bits
//!   below <seed> <bound> <n> -> u64...
//!   uniform <seed> <lo bits> <hi bits> <n> -> bits...
//!   fill <seed> <len> -> hex
//!   hash64 <hex> -> u64
//!   set_hash <n> <bitmap> <hex> -> u64

use blt2_net::dsseq::set_hash;
use blt2_net::rng::{hash64, Rng};

use crate::{hexs, Out};

fn join(v: impl Iterator<Item = String>) -> String {
    v.collect::<Vec<_>>().join(" ")
}

pub fn gen() -> Out {
    let mut o = Out::new("rng", "rng.rs (xoshiro256** / SplitMix64 / hash64) and dsseq::set_hash");
    for seed in [0u64, 1, 7, 42, 0xDEAD_BEEF, u64::MAX, 0x5eed] {
        let mut r = Rng::new(seed);
        o.line(&format!("new {} 12 -> {}", seed, join((0..12).map(|_| r.next_u64().to_string()))));
        let mut r = Rng::derive(seed, 0x5eed);
        o.line(&format!("derive {} {} 6 -> {}", seed, 0x5eed, join((0..6).map(|_| r.next_u64().to_string()))));
        let mut r = Rng::new(seed);
        o.line(&format!("f64 {} 8 -> {}", seed, join((0..8).map(|_| r.f64().to_bits().to_string()))));
        let mut r = Rng::new(seed);
        o.line(&format!("below {} 1000 8 -> {}", seed, join((0..8).map(|_| r.below(1000).to_string()))));
        let mut r = Rng::new(seed);
        let (lo, hi): (f64, f64) = (0.0, 2.0 * 1000.0 / 59.8261);
        o.line(&format!(
            "uniform {} {} {} 8 -> {}",
            seed,
            lo.to_bits(),
            hi.to_bits(),
            join((0..8).map(|_| r.uniform(lo, hi).to_bits().to_string()))
        ));
        let mut r = Rng::new(seed);
        let mut b = vec![0u8; 37];
        r.fill(&mut b);
        o.line(&format!("fill {} 37 -> {}", seed, hexs(&b)));
    }
    let mut r = Rng::new(99);
    for len in [0usize, 1, 7, 8, 32, 100, 512] {
        let mut b = vec![0u8; len];
        r.fill(&mut b);
        o.line(&format!("hash64 {} -> {}", if b.is_empty() { "-".to_string() } else { hexs(&b) }, hash64(&b)));
    }
    for (n, bm, len) in [(0u64, 0u16, 0usize), (1, 1, 32), (77, 0x0F, 128), (1_000_000, 0xFF, 256)] {
        let mut b = vec![0u8; len];
        r.fill(&mut b);
        o.line(&format!(
            "set_hash {} {} {} -> {}",
            n,
            bm,
            if b.is_empty() { "-".to_string() } else { hexs(&b) },
            set_hash(n, bm, &b)
        ));
    }
    o
}
