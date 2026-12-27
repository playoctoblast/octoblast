#![no_main]
//! The lobby with the live unit's flags: request programs and raw lines (`LobbyHarness`).
use libfuzzer_sys::fuzz_target;

fuzz_target!(|data: &[u8]| {
    let mut h = blt2_net::fuzzing::LobbyHarness::new();
    h.run(data);
});
