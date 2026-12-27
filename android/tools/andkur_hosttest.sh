#!/usr/bin/env bash
# andkur_hosttest.sh [OUTDIR] -- [3.7 Y-ANDKUR]: build and run android/tests/inet_host_knob_test.cpp on this Mac (the phone's
# internet-hosting switch, android/src/android_inet_host.h). Also checks that the shipped CMake default of BLT2_ANDROID_INET_HOST
# is ON and that main_desktop.cpp hands the switch to AppConfig::console_inet_host on Android. No device, no download.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/andkur_hosttest}"
mkdir -p "$OUT"
nice -n 10 clang++ -std=c++17 -O1 -g -Wall -Wextra -Werror -o "$OUT/inet_host_knob_test" "$ROOT/android/tests/inet_host_knob_test.cpp"
"$OUT/inet_host_knob_test"
grep -Eq '^option\(BLT2_ANDROID_INET_HOST "[^"]*" ON\)$' "$ROOT/android/CMakeLists.txt" ||
  { echo "FAIL: android/CMakeLists.txt does not ship BLT2_ANDROID_INET_HOST ON" >&2; exit 1; }
grep -q 'o.app.console_inet_host = blt2_android_inet_host();' "$ROOT/app20/host/desktop/main_desktop.cpp" ||
  { echo "FAIL: main_desktop.cpp does not set AppConfig::console_inet_host on Android" >&2; exit 1; }
grep -q 'android_inet_host.cpp' "$ROOT/android/CMakeLists.txt" ||
  { echo "FAIL: android_inet_host.cpp is not in libmain" >&2; exit 1; }
echo "andkur_hosttest: OK"
