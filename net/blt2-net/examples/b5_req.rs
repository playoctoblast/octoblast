//! b5_req ADDR 'JSON REQUEST' -- one lobby request over B2L/3 (TOFU key), the answer line on stdout.
//! A test tool of the B5-2 gate (tools/sey8_gate.py file2): the gate's Python speaks no X25519 / ChaCha20; this is the real
//! channel client of the crate (`lobby_chan::Client`). Local use only: the address is whatever the caller passes.
use std::net::SocketAddr;

fn main() {
    let a: Vec<String> = std::env::args().collect();
    if a.len() != 3 {
        eprintln!("usage: b5_req 127.0.0.1:PORT 'JSON REQUEST'");
        std::process::exit(2);
    }
    let addr: SocketAddr = a[1].parse().expect("address");
    let mut c = blt2_net::lobby_chan::Client::tofu(addr).expect("keys");
    match c.request(addr, &a[2]) {
        Ok(s) => println!("{}", s.trim_end()),
        Err(e) => {
            eprintln!("request failed: {:?}", e);
            std::process::exit(1);
        }
    }
}
