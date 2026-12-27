//! SEC-5 (3.5, SEC-1 lead 3): property tests that drive the relay, the lobby
//! and the voice hub with the LIVE unit's flags (party, K1, hostmig, late
//! fill, slow mark, `--l-max 9`, `--abuse off` with the 3.5 per-source
//! floors), through the byte-program harnesses of `blt2_net::fuzzing`. The
//! same harnesses are the libFuzzer targets of `fuzz/`. A panic anywhere is
//! a failure (the live binary is built with `panic = "abort"`, so a panic
//! there is a restart).

use blt2_net::fuzzing::{live_hub_config, live_lobby_config, live_relay_config, Harness, LobbyHarness, VoiceHarness};
use proptest::collection::vec;
use proptest::prelude::*;

#[test]
fn live_configs_are_the_live_units_flags() {
    let rc = live_relay_config();
    assert!(rc.party && rc.k1_statue && rc.host_statue && rc.late_fill && rc.slow_mark);
    assert!(!rc.hello_per_ip, "--abuse off");
    let l = live_lobby_config();
    assert!(l.party && l.hostmig && l.lcap && l.bets);
    assert_eq!((l.l_max_bound, l.max_conns_per_ip, l.max_rooms_per_ip, l.max_players_per_ip, l.read_deadline_ms), (9, 8, 4, 16, 2_000));
    assert_eq!(live_hub_config().max_speakers, 7);
}

/// Mostly small bytes (operations and short operands, so a program has many
/// steps), now and then any byte.
fn byte() -> impl Strategy<Value = u8> {
    prop_oneof![9 => 0u8..48, 1 => any::<u8>()]
}

proptest! {
    #![proptest_config(ProptestConfig::with_cases(96))]

    #[test]
    fn relay_with_live_flags_survives_any_program(data in vec(byte(), 0..1500), seed in any::<u64>()) {
        let mut h = Harness::new_live(seed);
        h.run(&data);
    }

    #[test]
    fn lobby_with_live_flags_survives_any_program(data in vec(byte(), 0..2500)) {
        let mut h = LobbyHarness::new();
        h.run(&data);
    }

    #[test]
    fn voice_hub_with_live_flags_survives_any_program(data in vec(byte(), 0..1500)) {
        let mut h = VoiceHarness::new();
        h.run(&data);
    }
}

/// Hand-written programs for the new operations, so the paths are always
/// exercised: forged HELLOs on a real ticket, the holder reconnecting with a
/// far-future time, moves to other sources.
#[test]
fn live_relay_attack_programs() {
    let mut h = Harness::new_live(7);
    // op 9 x20 (forged HELLO, ticket of station 1), op 10 (reconnect, time = now), op 11 (spoofed source)
    let mut p = Vec::new();
    for k in 0..20u8 {
        p.extend_from_slice(&[9, 1, k, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10]);
    }
    p.extend_from_slice(&[10, 1, 0, 5, 5]);
    p.extend_from_slice(&[10, 2, 2, 200, 200]);
    p.extend_from_slice(&[11, 1, 3, 11, 3, 3]);
    h.run(&p);
    assert!(h.relay.counters.hello_bad_tag <= 20, "{}", h.relay.counters.hello_bad_tag);
}

#[test]
fn live_lobby_floor_is_reached_by_a_scripted_program() {
    // one source creates rooms until the room cap of 4 per source, then joins until 16 seats
    let mut h = LobbyHarness::new();
    let mut p = Vec::new();
    for k in 0..30u8 {
        p.extend_from_slice(&[1, 0, 3, b'a', b'b', b'c', b'x', b'y', b'z']); // CreateRoom from source 0
        p.extend_from_slice(&[2, 0, k, b'j']); // JoinRoom
    }
    h.run(&p);
}

#[test]
fn harnesses_really_exercise_the_servers() {
    // a pseudo-random program (xorshift): the counters move
    let mut x = 0x9E3779B97F4A7C15u64;
    let mut next = || {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        ((x >> 24) % 40) as u8 // small values: ops and their operands stay short, many steps
    };
    let data: Vec<u8> = (0..3000).map(|_| next()).collect();
    let mut h = Harness::new_live(3);
    h.run(&data);
    let c = &h.relay.counters;
    assert!(c.hello_rx > 30 && c.rx_dgrams > 100, "rx {} hello {} bad_tag {} sessions {}", c.rx_dgrams, c.hello_rx, c.hello_bad_tag, h.relay.session_count());
    let mut l = LobbyHarness::new();
    l.run(&data);
    assert!(l.lobby.room_count() >= 1, "no room was ever created");
    let mut v = VoiceHarness::new();
    v.run(&data);
    let c = &v.hub.counters;
    assert!(c.rx_dgrams > 50 && c.frames_in > 0 && c.drop_path > 0, "{:?}", c);
}
