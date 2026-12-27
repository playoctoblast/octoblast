#![no_main]
//! The relay with the live unit's flags: byte programs of datagrams, records, forged and future-dated HELLOs,
//! spoofed sources (`blt2_net::fuzzing::Harness::new_live`).
use libfuzzer_sys::fuzz_target;

fuzz_target!(|data: &[u8]| {
    let mut h = blt2_net::fuzzing::Harness::new_live(1);
    h.run(data);
});
