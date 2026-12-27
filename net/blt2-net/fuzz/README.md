# libFuzzer targets (SEC-5, 3.5)

Three targets over `blt2_net::fuzzing` with the live unit's flags: `relay_live`, `lobby_live`, `voice_live`.
`cargo install cargo-fuzz` was not run (see docs/v35/SEC-5.md), so the targets are built by hand from `libfuzzer-sys`
in the offline cargo cache (stable cargo, nightly rustc):

```sh
cd net/blt2-net/fuzz
export CARGO_TARGET_DIR=<scratch>/fuzz-target
RUSTFLAGS="-C passes=sancov-module -C llvm-args=-sanitizer-coverage-level=4 \
  -C llvm-args=-sanitizer-coverage-inline-8bit-counters -C llvm-args=-sanitizer-coverage-pc-table \
  -C llvm-args=-sanitizer-coverage-trace-compares --cfg fuzzing -C debug-assertions -C codegen-units=1 -C opt-level=1" \
  ~/.cargo/bin/cargo +nightly-2026-10-06 build --offline --release --target aarch64-apple-darwin --bins
# (--target keeps the coverage flags off the build scripts; use the host triple of your machine)
mkdir -p corpus/relay_live
$CARGO_TARGET_DIR/aarch64-apple-darwin/release/relay_live corpus/relay_live -max_total_time=120 -max_len=1500 -rss_limit_mb=2048
```

The same harnesses run under proptest in `tests/fuzz_live.rs` (`cargo test --offline --test fuzz_live`).
Corpus and artifacts are not committed.
