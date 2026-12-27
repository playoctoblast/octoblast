#!/usr/bin/env bash
# andkapanis_hosttest.sh [OUTDIR] [ITERATIONS] -- AND-KAPANIS (H-113): build and run android/tests/audio_quit_stress_test.cpp on this Mac.
# The phone's shared-output code (android/src/audio_out_mux.cpp, android_audio_out.cpp) runs under a FAKE SDL audio core in which a second
# close of a device that SDL_AudioQuit is closing is the crash of 1 Dec 2026 (double SDL_WaitThread / SDL_free). One child process per
# iteration: clients open / close, the helper ticks, the app quits. Nothing is downloaded; no sound is played (the "device" is a thread).
#   BASE=1   run the same test against the sources of v35/int (git show), which must FAIL (the reproduction).
#   SAN=thread | SAN=address   build with that sanitizer.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/andkapanis_hosttest}"
N="${2:-1000}"
SDL_PREFIX="${SDL_PREFIX:-/opt/homebrew}"
mkdir -p "$OUT"
SAN_FLAG=()
[ -z "${SAN:-}" ] || SAN_FLAG=("-fsanitize=$SAN")
SRC="$ROOT/android/src"
DEF=()
BIN="$OUT/audio_quit_stress_test${SAN:+_$SAN}"
if [ -n "${BASE:-}" ]; then
  SRC="$OUT/base_src/android/src"
  mkdir -p "$SRC"
  for f in audio_out_mux.cpp audio_out_mux.h android_audio_out.cpp android_audio_out.h; do
    git -C "$ROOT" show "${BASE_REF:-v35/int}:android/src/$f" > "$SRC/$f"
  done
  mkdir -p "$OUT/base_src/android/tests"
  cp "$ROOT/android/tests/audio_quit_stress_test.cpp" "$OUT/base_src/android/tests/"
  ROOT_T="$OUT/base_src"
  DEF=(-DSTRESS_BASE)
  BIN="$OUT/audio_quit_stress_test_base${SAN:+_$SAN}"
else
  ROOT_T="$ROOT"
fi
RENAME=(
  -DSDL_OpenAudioDevice=fake_SDL_OpenAudioDevice -DSDL_CloseAudioDevice=fake_SDL_CloseAudioDevice
  -DSDL_PauseAudioDevice=fake_SDL_PauseAudioDevice -DSDL_LockAudioDevice=fake_SDL_LockAudioDevice
  -DSDL_UnlockAudioDevice=fake_SDL_UnlockAudioDevice -DSDL_GetAudioDeviceStatus=fake_SDL_GetAudioDeviceStatus
  -DSDL_WasInit=fake_SDL_WasInit -DSDL_GetCurrentAudioDriver=fake_SDL_GetCurrentAudioDriver
)
nice -n 10 clang++ -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter ${SAN_FLAG[@]+"${SAN_FLAG[@]}"} ${DEF[@]+"${DEF[@]}"} "${RENAME[@]}" \
  -I"$SDL_PREFIX/include/SDL2" -o "$BIN" \
  "$ROOT_T/android/tests/audio_quit_stress_test.cpp" "$SRC/audio_out_mux.cpp" "$SRC/android_audio_out.cpp" \
  -L"$SDL_PREFIX/lib" -lSDL2 -pthread
"$BIN" "$N"
