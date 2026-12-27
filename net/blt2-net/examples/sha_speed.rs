// SEC-3: per-datagram cost of the lanes' AEAD (B2W/3, B2V/2) on the server side.
// `cargo run --release --offline --example sha_speed` (the name is kept from the 3.1 HMAC benchmark).
use blt2_net::proto::crypto::{LaneKey, DIR_C2S};
use blt2_net::proto::wire::HEADER_LEN;
use std::time::Instant;

fn bench(len: usize, n: u32) {
    let k = LaneKey::new(&[1u8; 32], DIR_C2S);
    let mut d = vec![7u8; len - 16];
    d[3] = 0; // DATA
    let t = Instant::now();
    let mut acc = 0u8;
    for i in 1..=n {
        let mut b = d.clone();
        b[12..16].copy_from_slice(&i.to_le_bytes());
        k.seal_datagram(&mut b);
        acc ^= b[b.len() - 1];
    }
    let seal = t.elapsed().as_secs_f64() / n as f64 * 1e6;
    let mut b = d.clone();
    b[12..16].copy_from_slice(&1u32.to_le_bytes());
    k.seal_datagram(&mut b);
    let t = Instant::now();
    for _ in 0..n {
        acc ^= k.open_datagram(&b).map_or(0, |p| p[HEADER_LEN]);
    }
    let open = t.elapsed().as_secs_f64() / n as f64 * 1e6;
    println!("ChaCha20-Poly1305 datagram {len:4} B: seal {seal:.2} us, open {open:.2} us ({acc})");
}

fn main() {
    for len in [64, 120, 300, 600, 1200] {
        bench(len, 200_000);
    }
}
