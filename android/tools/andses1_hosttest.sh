#!/usr/bin/env bash
# andses1_hosttest.sh [OUTDIR] -- AND-SES-1: build and run android/tests/audio_out_mux_test.cpp on this Mac (no Android, no device).
# The test compiles the phone's shared-output code (android/src/audio_out_mux.cpp, android_audio_out.cpp) and the REAL playback
# openers it serves (app20/session/sdl_io.cpp, app20/sfx/menu_sfx_sdl.h) against a fake SDL device layer that allows ONE open
# output (the -D renames below send the app's SDL audio calls where the phone's --wrap sends them). SDL's own library (Homebrew)
# is linked only for SDL_AudioStream (the rate converter of the phone) and the symbols sdl_io.cpp references but never calls here.
# Runs twice: the shared output (must PASS every check) and the old path, BLT2_ANDROID_AUDIO_MUX=0 (must reproduce T2B-1).
# With SAN=thread or SAN=address the same binary runs under that sanitizer. Nothing is downloaded.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/andses1_hosttest}"
SDL_PREFIX="${SDL_PREFIX:-/opt/homebrew}"
mkdir -p "$OUT"
SAN_FLAG=()
[ -z "${SAN:-}" ] || SAN_FLAG=("-fsanitize=$SAN")
RENAME=(
  -DSDL_OpenAudioDevice=fake_SDL_OpenAudioDevice -DSDL_CloseAudioDevice=fake_SDL_CloseAudioDevice
  -DSDL_PauseAudioDevice=fake_SDL_PauseAudioDevice -DSDL_LockAudioDevice=fake_SDL_LockAudioDevice
  -DSDL_UnlockAudioDevice=fake_SDL_UnlockAudioDevice -DSDL_GetAudioDeviceStatus=fake_SDL_GetAudioDeviceStatus
  -DSDL_WasInit=fake_SDL_WasInit -DSDL_GetCurrentAudioDriver=fake_SDL_GetCurrentAudioDriver
)
nice -n 10 clang++ -std=c++17 -O1 -g -Wall -Wextra -Wno-unused-parameter ${SAN_FLAG[@]+"${SAN_FLAG[@]}"} "${RENAME[@]}" \
  -I"$SDL_PREFIX/include/SDL2" -I"$ROOT/app20" -I"$ROOT/app20/session" -o "$OUT/audio_out_mux_test" \
  "$ROOT/android/tests/audio_out_mux_test.cpp" "$ROOT/android/src/audio_out_mux.cpp" "$ROOT/android/src/android_audio_out.cpp" \
  "$ROOT/app20/session/sdl_io.cpp" -L"$SDL_PREFIX/lib" -lSDL2 -pthread
"$OUT/audio_out_mux_test"
"$OUT/audio_out_mux_test" --old
