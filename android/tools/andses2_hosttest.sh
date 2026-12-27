#!/usr/bin/env bash
# andses2_hosttest.sh [OUTDIR] -- AND-SES-2: build and run android/tests/voice_out_mux_test.cpp on this Mac (no phone, no network,
# no sound output: the "device" is a thread). The REAL voice engine (app20/voice, vendored Opus + SpeexDSP) plays its own frames
# (loopback, an injected tone) through the phone's shared output (android/src/audio_out_mux.cpp) pulled in real time; the test
# requires the voice AUDIBLE on the device in the room, in the game (on top of the game sound) and back in the room, and the
# engine's receive line to name every stage. Nothing is downloaded (SDL2 of the machine, for SDL_AudioStream only). The CMake
# project is written into OUTDIR (android/tests holds sources only).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${1:-${TMPDIR:-/tmp}/andses2_hosttest}"
mkdir -p "$OUT/src"
cat > "$OUT/src/CMakeLists.txt" <<CMK
cmake_minimum_required(VERSION 3.16)
project(andses2_voice_out_mux C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ROOT "$ROOT")
set(APP20 \${ROOT}/app20)
find_package(SDL2 REQUIRED)
find_package(Threads REQUIRED)
include(\${APP20}/third_party/opus/opus_sources.cmake)
include(\${APP20}/third_party/speexdsp/speexdsp_sources.cmake)
file(GLOB VOICE_SOURCES \${APP20}/voice/*.cpp)
add_executable(voice_out_mux_test \${ROOT}/android/tests/voice_out_mux_test.cpp \${ROOT}/android/src/audio_out_mux.cpp
               \${VOICE_SOURCES} \${APP20}/app/net_sock.cpp)
target_include_directories(voice_out_mux_test PRIVATE \${APP20})
target_compile_options(voice_out_mux_test PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(voice_out_mux_test PRIVATE blt2_opus blt2_speexdsp SDL2::SDL2 Threads::Threads)
CMK
nice -n 10 cmake -S "$OUT/src" -B "$OUT/build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  ${SDL_PREFIX:+-DCMAKE_PREFIX_PATH="$SDL_PREFIX"} >/dev/null
nice -n 10 cmake --build "$OUT/build" -j 8 >/dev/null
"$OUT/build/voice_out_mux_test"
