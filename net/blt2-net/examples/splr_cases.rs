//! SEY-6: differential check of the Rust and the C++ SPLR v1 decoders.
//!
//!   cargo run --offline --example splr_cases -- gen N SEED OUT.cases   write N cases (synthetic only)
//!   cargo run --offline --example splr_cases -- run IN.cases            print one result line per case
//!
//! Cases: the 13 golden vectors and canonical encodings of generated game-like and arbitrary streams, each also
//! mutated (flip, insert, delete, truncate, splice) and given the right or a wrong set count, plus random bytes.
//! A line is "C <count> <hex>"; a result is "OK <sha256 of the decoded sets>" or "ERR <error>". `splr_tests cases`
//! prints the same for the C++ decoder; the two outputs must be identical (diff).

use blt2_net::splr::*;

struct X(u64);
impl X {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn below(&mut self, n: u64) -> u64 {
        if n == 0 { 0 } else { self.next() % n }
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn gen_stream(x: &mut X) -> Vec<Set> {
    let len = 1 + x.below(200) as usize;
    let seats = 1 + x.below(8) as u32;
    let mut bitmap = ((1u32 << seats) - 1) as u16;
    let dl: u16 = match x.below(6) {
        0 => x.below(65) as u16,
        1 => 65 + x.below(444) as u16 / seats as u16,
        _ => 32,
    };
    let dl = dl.min(508 / seats as u16);
    let mut recs = vec![vec![0u8; dl as usize]; 8];
    let (mut epoch, mut n, mut rng) = (x.below(3) as u32, x.next() as u32, x.next() as u32);
    let mut out: Vec<Set> = Vec::new();
    for _ in 0..len {
        match x.below(20) {
            0..=9 => {}
            10..=13 if dl > 0 => {
                let s = x.below(8) as usize;
                let at = x.below(dl as u64) as usize;
                recs[s][at] = x.next() as u8;
            }
            14 => {
                for _ in 0..x.below(300) {
                    rng = lcg(rng);
                }
            }
            15 => rng = x.next() as u32,
            16 => bitmap = (bitmap ^ (1 << x.below(seats as u64))) & (((1u32 << seats) - 1) as u16),
            17 => n = n.wrapping_add(x.below(4) as u32),
            18 => epoch = epoch.wrapping_add(1),
            _ => {}
        }
        let mut data = Vec::new();
        for (a, r) in recs.iter_mut().enumerate() {
            if bitmap >> a & 1 != 0 {
                if dl == 32 && x.below(50) != 0 {
                    r[12..16].copy_from_slice(&rng.to_le_bytes());
                }
                data.extend_from_slice(r);
            }
        }
        let s = Set { epoch, n, bitmap, data_len: dl, data };
        if out.last().map_or(true, |p| p.epoch != s.epoch || p.n != s.n) {
            out.push(s);
        }
        n = n.wrapping_add(1);
    }
    out
}

fn mutate(x: &mut X, mut b: Vec<u8>) -> Vec<u8> {
    for _ in 0..1 + x.below(4) {
        let i = x.below(b.len() as u64 + 1) as usize;
        match x.below(5) {
            0 if i < b.len() => b[i] ^= (x.next() as u8) | 1,
            1 => b.insert(i, x.next() as u8),
            2 if i < b.len() => {
                b.remove(i);
            }
            3 => b.truncate(i),
            _ if i < b.len() => b[i] = [0x00, 0x20, 0x80, 0xFE, 0xFF, 0x07, 0x10][x.below(7) as usize],
            _ => {}
        }
    }
    b
}

fn gen(n: usize, seed: u64, path: &str) {
    let mut x = X(seed | 1);
    let vs = parse_vectors(include_str!("../tests/golden/splr_v1_vectors.txt")).unwrap();
    let mut lines = Vec::new();
    for v in &vs {
        lines.push(format!("C {} {}", v.count, hex(&v.encoded)));
    }
    while lines.len() < n {
        let (enc, count) = match x.below(10) {
            0..=2 => {
                let v = &vs[x.below(vs.len() as u64) as usize];
                (v.encoded.clone(), v.count)
            }
            3 => {
                let b: Vec<u8> = (0..x.below(300)).map(|_| x.next() as u8).collect();
                (b, 1 + x.below(600) as usize)
            }
            _ => {
                let s = gen_stream(&mut x);
                (encode_stream(&s, 0).unwrap().0, s.len())
            }
        };
        let (enc, count) = match x.below(4) {
            0 => (enc, count),
            1 => (mutate(&mut x, enc), (count as i64 + x.below(3) as i64 - 1).clamp(1, 600) as usize),
            _ => (mutate(&mut x, enc), count.min(600)),
        };
        lines.push(format!("C {} {}", count.clamp(1, 600), if enc.is_empty() { "-".into() } else { hex(&enc) }));
    }
    std::fs::write(path, lines.join("\n") + "\n").expect("write");
}

fn unhex(s: &str) -> Vec<u8> {
    if s == "-" {
        return Vec::new();
    }
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
}

fn run(path: &str) {
    let text = std::fs::read_to_string(path).expect("read");
    let mut out = String::new();
    for line in text.lines() {
        let Some(rest) = line.strip_prefix("C ") else { continue };
        let mut w = rest.split(' ');
        let count: usize = w.next().unwrap().parse().unwrap();
        let b = unhex(w.next().unwrap_or("-"));
        let mut sets = Vec::new();
        match Decoder::new().decode(&b, count, &mut sets) {
            Ok(()) => out += &format!("OK {}\n", hex(&canon_sha256(&sets))),
            Err(e) => out += &format!("ERR {e:?}\n"),
        }
    }
    print!("{out}");
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    match a.get(1).map(String::as_str) {
        Some("gen") if a.len() >= 5 => gen(a[2].parse().unwrap(), a[3].parse().unwrap(), &a[4]),
        Some("run") if a.len() >= 3 => run(&a[2]),
        _ => {
            eprintln!("usage: splr_cases gen N SEED OUT | run IN");
            std::process::exit(2);
        }
    }
}
