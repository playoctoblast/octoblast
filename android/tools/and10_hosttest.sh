#!/usr/bin/env bash
# and10_hosttest.sh [OUTDIR] -- AND-10: build and run android/tests/mic_session_test.cpp on this machine (plain C++17, no Android).
# With SAN=thread or SAN=address the same test runs under that sanitizer. Nothing is downloaded.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/and10_hosttest}"
mkdir -p "$OUT"
SAN_FLAG=()
[ -z "${SAN:-}" ] || SAN_FLAG=("-fsanitize=$SAN")
nice -n 10 clang++ -std=c++17 -O1 -g -Wall -Wextra ${SAN_FLAG[@]+"${SAN_FLAG[@]}"} -o "$OUT/mic_session_test" \
  "$ROOT/android/tests/mic_session_test.cpp" "$ROOT/android/src/voice_mic_session.cpp" -pthread
"$OUT/mic_session_test"
