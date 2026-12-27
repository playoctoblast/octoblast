//! M5: automatic L by history length (relay::compute_l_explained; PLAN §3.6,
//! user decision PLAN §8 Q2: L in 2..=9, the 150 ms protocol bound
//! `dsseq::L_MAX`; ruling 92: the default automatic ceiling is L = 5, 83 ms,
//! `dsseq::L_AUTO_MAX_DEFAULT`).
use blt2_net::dsseq;
use blt2_net::relay::{compute_l_explained, parse_l_policy, LInput, LPolicy, RelayConfig, L_NO_HISTORY, L_REPLAY_ROWS_MAX};

fn series(secs: f64, one_way_ms: f64) -> Vec<(f64, Option<f64>)> {
    let n = (secs * 60.0) as usize;
    (0..n).map(|i| (i as f64 * 1000.0 / 60.0, Some(one_way_ms))).collect()
}

fn input(secs: f64, one_way_ms: f64, members: usize) -> LInput {
    let s: Vec<_> = (0..members).map(|_| series(secs, one_way_ms)).collect();
    let n = (secs * 60.0) as usize;
    LInput {
        series: s,
        all_rtt: vec![one_way_ms * 2.0; n * members],
        span_ok: secs >= 5.0,
        members: (0..members).map(|m| (m as u8, n, n, secs)).collect(),
        spikes: Vec::new(),
    }
}

#[test]
fn no_history_gives_the_conservative_default() {
    let i = LInput { series: vec![], all_rtt: vec![], span_ok: false, members: vec![], spikes: vec![] };
    let (l, why) = compute_l_explained(&i, 2, 9);
    assert_eq!(l, L_NO_HISTORY);
    assert!(why.contains("no history"), "{}", why);
}

#[test]
fn short_history_uses_the_quantile_rule_plus_one() {
    // RTT 100 ms: ceil((100 + 8) / 16.7) = 7, + 1 frame of margin = 8
    let (l, why) = compute_l_explained(&input(3.0, 50.0, 2), 2, 9);
    assert_eq!(l, 8, "{}", why);
    assert!(why.contains("history < 5 s"), "{}", why);
}

#[test]
fn partial_and_full_history_replay() {
    let (l, why) = compute_l_explained(&input(20.0, 2.5, 2), 2, 9);
    assert_eq!(l, 2, "{}", why);
    assert!(why.contains("partial"), "{}", why);
    let (l, why) = compute_l_explained(&input(61.0, 2.5, 2), 2, 9);
    assert_eq!(l, 2, "{}", why);
    assert!(why.contains("60 s of"), "{}", why);
}

#[test]
fn ceiling_is_nine() {
    // the protocol bound (`--l-max 9`): one-way 100 ms, no L <= 9 meets the
    // targets; the game waits instead
    let (l, why) = compute_l_explained(&input(20.0, 100.0, 2), 2, 9);
    assert_eq!(l, 9, "{}", why);
}

/// Ruling 92 (83 ms stays): every mode's default policy, and the binaries
/// without `--l-max`, stop the automatic L at 5 (83 ms); above it the game
/// waits briefly, as before.
#[test]
fn default_auto_ceiling_is_five_83_ms() {
    assert_eq!(dsseq::L_AUTO_MAX_DEFAULT, 5);
    assert_eq!(LPolicy::default_policy(), LPolicy::Auto { min: 2, max: 5, history_s: 60.0 });
    assert_eq!(RelayConfig::lan().l_policy, LPolicy::default_policy());
    assert_eq!(RelayConfig::dedicated().l_policy, LPolicy::default_policy());
    // blt2-server / netprobe: no `--l`, or `--l auto`, with the default `--l-max`
    assert_eq!(parse_l_policy(None, dsseq::L_AUTO_MAX_DEFAULT).unwrap(), LPolicy::default_policy());
    assert_eq!(parse_l_policy(Some("auto".into()), dsseq::L_AUTO_MAX_DEFAULT).unwrap(), LPolicy::default_policy());
    // one-way 100 ms under the default ceiling: L = 5, targets not met (the game waits)
    let LPolicy::Auto { min, max, .. } = LPolicy::default_policy() else { unreachable!() };
    let (l, why) = compute_l_explained(&input(20.0, 100.0, 2), min, max);
    assert_eq!(l, 5, "{}", why);
    assert!(why.contains("not met"), "{}", why);
}

/// `--l-max N` and a fixed `--l N` still take the whole protocol range
/// L_MIN..=L_MAX (2..=9); outside it they are refused.
#[test]
fn l_max_flag_keeps_the_protocol_bound() {
    assert_eq!(dsseq::L_MAX, 9);
    for n in dsseq::L_MIN..=dsseq::L_MAX {
        assert_eq!(parse_l_policy(None, n).unwrap(), LPolicy::Auto { min: 2, max: n, history_s: 60.0 });
        assert_eq!(parse_l_policy(Some(n.to_string()), dsseq::L_AUTO_MAX_DEFAULT).unwrap(), LPolicy::Fixed(n));
    }
    assert!(parse_l_policy(None, 1).is_err());
    assert!(parse_l_policy(None, 10).is_err());
    assert!(parse_l_policy(Some("10".into()), dsseq::L_AUTO_MAX_DEFAULT).is_err());
}

/// `rows[m]` samples per member spread evenly over `secs`, one-way delay
/// `one_way_ms`, every 33rd lost
fn rows_input(rows: &[usize], secs: f64, one_way_ms: f64) -> LInput {
    let series: Vec<Vec<(f64, Option<f64>)>> = rows
        .iter()
        .map(|&n| {
            (0..n)
                .map(|i| (i as f64 * secs * 1000.0 / n as f64, if i % 33 == 32 { None } else { Some(one_way_ms) }))
                .collect()
        })
        .collect();
    let all: usize = rows.iter().sum();
    LInput {
        series,
        all_rtt: vec![one_way_ms * 2.0; all],
        span_ok: true,
        members: rows.iter().enumerate().map(|(m, &n)| (m as u8, n, n, secs)).collect(),
        spikes: Vec::new(),
    }
}

/// R-1c: the replay takes at most L_REPLAY_ROWS_MAX history rows. A real
/// room stays far below (a member's rows are the datagrams it sent in the
/// window: 8 players ~85 k; even all 8 at the parent's ~320/s ~154 k); a
/// larger input -- only a modified client can make one -- takes the
/// RTT-quantile rule instead of a replay.
#[test]
fn replay_rows_cap_spares_real_rooms() {
    // 8 members at 320 datagrams/s for 60 s: replayed as before
    let (l, why) = compute_l_explained(&rows_input(&[19_200; 8], 60.0, 2.5), 2, 9);
    assert_eq!(l, 2, "{}", why);
    assert!(why.starts_with("replay of 60 s"), "{}", why);
    // RTT 100 ms: replayed at the cap; the quantile rule says 7 + 1 = 8
    let per = L_REPLAY_ROWS_MAX / 8;
    let (l, why) = compute_l_explained(&rows_input(&[per; 8], 60.0, 50.0), 2, 9);
    assert!((2..=9).contains(&l), "{}", why);
    assert!(why.starts_with("replay of 60 s"), "at the cap: {}", why);
    let mut over = vec![per; 8];
    over[3] += 1;
    let (l, why) = compute_l_explained(&rows_input(&over, 60.0, 50.0), 2, 9);
    assert_eq!(l, 8, "{}", why);
    assert!(why.starts_with(&format!("history of {} rows > {} (R-1c, no replay)", L_REPLAY_ROWS_MAX + 1, L_REPLAY_ROWS_MAX)), "{}", why);
    assert!(why.contains("RTT-quantile rule p99.5 + 1 frame -> L=8"), "{}", why);
}
