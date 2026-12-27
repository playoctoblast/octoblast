#![no_main]
//! The voice hub with the live unit's flags: datagrams, spoofed sources, future-dated HELLOs (`VoiceHarness`).
use libfuzzer_sys::fuzz_target;

fuzz_target!(|data: &[u8]| {
    let mut h = blt2_net::fuzzing::VoiceHarness::new();
    h.run(data);
});
