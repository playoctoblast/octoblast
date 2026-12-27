#!/usr/bin/env bash
# arkaplan_hosttest.sh [OUTDIR] -- Q-ARKAPLAN (H-508): build and run android/tests/audio_background_test.cpp on this Mac.
# The phone's shared-output code (android/src/audio_out_mux.cpp, android_audio_out.cpp) under a FAKE of SDL's OpenSL ES output, whose
# close waits without a limit for a player that SDL paused when the app was hidden. No sound is played, nothing is downloaded.
#   BASE=1 [BASE_REF=17472cc4]   the same test against the sources before the fix (git show): the leavings must HANG.
#   SAN=thread | SAN=address     build with that sanitizer.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/arkaplan_hosttest}"
SDL_PREFIX="${SDL_PREFIX:-/opt/homebrew}"
mkdir -p "$OUT"
SAN_FLAG=()
[ -z "${SAN:-}" ] || SAN_FLAG=("-fsanitize=$SAN")
DEF=()
ROOT_T="$ROOT"
BIN="$OUT/audio_background_test${SAN:+_$SAN}"
if [ -n "${BASE:-}" ]; then
  ROOT_T="$OUT/base_src"
  mkdir -p "$ROOT_T/android/src" "$ROOT_T/android/tests"
  for f in audio_out_mux.cpp audio_out_mux.h android_audio_out.cpp android_audio_out.h; do
    git -C "$ROOT" show "${BASE_REF:-17472cc4}:android/src/$f" > "$ROOT_T/android/src/$f"
  done
  cp "$ROOT/android/tests/audio_background_test.cpp" "$ROOT_T/android/tests/"
  DEF=(-DBG_BASE)
  BIN="$OUT/audio_background_test_base${SAN:+_$SAN}"
fi
RENAME=(
  -DSDL_GetAudioDeviceStatus=fake_SDL_GetAudioDeviceStatus
  -DSDL_WasInit=fake_SDL_WasInit -DSDL_GetCurrentAudioDriver=fake_SDL_GetCurrentAudioDriver
)
nice -n 10 clang++ -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter ${SAN_FLAG[@]+"${SAN_FLAG[@]}"} ${DEF[@]+"${DEF[@]}"} "${RENAME[@]}" \
  -I"$SDL_PREFIX/include/SDL2" -o "$BIN" \
  "$ROOT_T/android/tests/audio_background_test.cpp" "$ROOT_T/android/src/audio_out_mux.cpp" "$ROOT_T/android/src/android_audio_out.cpp" \
  -L"$SDL_PREFIX/lib" -lSDL2 -pthread
"$BIN"
