# app20/lansrv: the C++ LAN server for Switch-hosted LAN rooms (ruling 69 F4, docs/V3_HOST_ROUNDOK_PLAN.md §3 F4,
# docs/V3_LANSRV.md). A standalone CMake project, outside the network identity scope (app20/cmake/blt2_app.cmake
# hashes app20/{session,host,app} only) and never added to the app build: app20/CMakeLists.txt is itself an
# identity input, so it gets no option for this (plan finding 7). The shipped LAN server stays the Rust
# blt2-server child; desktop gates run this one through BLT2_SERVER_BIN=blt2-lansrv.
#
#   cmake -S app20/lansrv -B <build> -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build <build> -j4 && ctest --test-dir <build> -R lansrv_
#
# Sans-IO C++17 core (lansrv_core) + a poll()-driven IO shell + the desktop binary blt2-lansrv. The B2W/2 codec
# and crypto are the frozen wp2/net_src files, compiled here read-only; the lobby JSON is app20/app's
# lobby_proto.cpp + json.cpp, also read-only; the B2V/1 voice wire and its crypto are app20/voice's wire.cpp +
# crypto.cpp (the voice hub, docs/V3_LANSRV.md §17), also read-only.
#
# Fuzzing (plan review R4): ctest lansrv_voice_fuzz is a seeded random harness (any compiler, 10^6 inputs). With a
# clang that has libFuzzer (e.g. Homebrew LLVM; Apple clang does not ship it), -DLANSRV_FUZZ=ON also builds
# lansrv_voice_fuzzer; configure that build dir with
#   -DCMAKE_CXX_COMPILER=<llvm>/bin/clang++ -DCMAKE_CXX_FLAGS="-fsanitize=fuzzer-no-link,address,undefined".
cmake_minimum_required(VERSION 3.16)
project(blt2_lansrv LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LANSRV_TESTS "Build the lansrv_* ctest suites" ON)
option(LANSRV_FUZZ "Build the libFuzzer target lansrv_voice_fuzzer (clang with -fsanitize=fuzzer)" OFF)

get_filename_component(BLT2_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
set(BLT2_NET_SRC ${BLT2_ROOT}/wp2/net_src)

# Floating point must round exactly as Rust does (the automatic-L replay compares IEEE bits with the Rust crate):
# no fused multiply-add contraction, no fast-math.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(LANSRV_FP_FLAGS -ffp-contract=off -fno-fast-math)
  set(LANSRV_WARN -Wall -Wextra -Wno-unused-parameter)
elseif(MSVC)
  set(LANSRV_FP_FLAGS /fp:precise)
  set(LANSRV_WARN /W3)
endif()
# VS-7 hygiene: no binary carries this machine's source paths (__FILE__ in asserts, debug info): the repository
# root is mapped to "." on every target of this project (GCC/Clang incl. MinGW and devkitPro; MSVC has no
# equivalent flag here and is not a lansrv target).
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  add_compile_options(-ffile-prefix-map=${BLT2_ROOT}=.)
endif()

# the frozen codec and crypto (read-only reuse; wp2/NET_SRC_SHA256.txt pins them)
add_library(lansrv_frozen STATIC ${BLT2_NET_SRC}/wm_net_codec.cpp ${BLT2_NET_SRC}/wm_net_crypto.cpp)
target_include_directories(lansrv_frozen PUBLIC ${BLT2_NET_SRC})
target_compile_options(lansrv_frozen PRIVATE ${LANSRV_FP_FLAGS})

# the lobby JSON of app20/app (serde's shapes, byte-identical), reused read-only
add_library(lansrv_lobby_json STATIC ${BLT2_ROOT}/app20/app/lobby_proto.cpp ${BLT2_ROOT}/app20/app/json.cpp
  # SEC-2: the B2L/3 lobby channel (app20/app/lobby_chan.cpp) and Monocypher (app/lobby_chan_mono.cpp), read-only reuse
  ${BLT2_ROOT}/app20/app/lobby_chan.cpp ${BLT2_ROOT}/app20/app/lobby_chan_mono.cpp)
target_include_directories(lansrv_lobby_json PUBLIC ${BLT2_ROOT}/app20)

# the B2V/1 voice wire and crypto of app20/voice (read-only reuse; the C++ client's, golden vectors shared with Rust)
add_library(lansrv_voice_wire STATIC ${BLT2_ROOT}/app20/voice/wire.cpp ${BLT2_ROOT}/app20/voice/crypto.cpp)
target_include_directories(lansrv_voice_wire PUBLIC ${BLT2_ROOT}/app20)

add_library(lansrv_core STATIC
  src/rng.cpp
  src/relay_link.cpp
  src/dsseq.cpp
  src/dsseq_late.cpp
  src/replaysim.cpp
  src/auto_l.cpp
  src/lan_limits.cpp
  src/relay_port.cpp
  src/vstation.cpp
  src/stats.cpp
  src/relay_core.cpp
  src/relay_ds.cpp
  src/relay_party.cpp
  src/relay_slow.cpp
  src/relay_slow_hooks.cpp
  src/relay_late.cpp
  src/splr_enc.cpp
  src/splr_dec.cpp
  src/relay_spect.cpp
  src/relay_b5.cpp
  src/replay_rec.cpp
  src/replay_points.cpp   # 3.7 Y-NOKTA: the round points beside a recording (<id>.b5p)
  src/party_rec.cpp   # 3.7 P-YEREL-PARTI: a same-device Party match's server recording (the app links it)
  src/cast_fwd.cpp    # 3.7 P-LANCAST: the cast forwarder's rules (the app links it)
  src/seed_wire.cpp
  src/relay_seed.cpp
  src/lobby.cpp
  src/lobby_wire.cpp
  src/lobby_spect.cpp
  src/lobby_private.cpp
  src/discovery.cpp
  src/net_os.cpp
  src/voice_hub.cpp
  src/voice_shell.cpp
  src/server.cpp
  src/inproc.cpp
)
target_include_directories(lansrv_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
find_package(Threads REQUIRED)
target_link_libraries(lansrv_core PUBLIC lansrv_frozen lansrv_lobby_json lansrv_voice_wire Threads::Threads)
target_compile_options(lansrv_core PRIVATE ${LANSRV_FP_FLAGS} ${LANSRV_WARN})
if(WIN32)
  target_link_libraries(lansrv_core PUBLIC bcrypt ws2_32)
endif()

# the desktop program: blt2-server's LAN command line (BLT2_SERVER_BIN=blt2-lansrv for the gates)
add_executable(blt2-lansrv src/main_lansrv.cpp)
target_link_libraries(blt2-lansrv PRIVATE lansrv_core)
target_compile_options(blt2-lansrv PRIVATE ${LANSRV_FP_FLAGS} ${LANSRV_WARN})

if(LANSRV_TESTS)
  enable_testing()
  add_executable(lansrv_tests
    tests/main.cpp
    tests/test_rng.cpp
    tests/test_link.cpp
    tests/test_dsseq.cpp
    tests/test_autol.cpp
    tests/test_lobby.cpp
    tests/test_server.cpp
    tests/test_relay.cpp
    tests/test_slow.cpp
    tests/test_voice.cpp
    tests/test_voice_fuzz.cpp
    tests/test_clock.cpp
    tests/test_net_fuzz.cpp
    tests/test_seed.cpp
    tests/test_replay_rec.cpp
    tests/test_party_rec.cpp   # 3.7 P-YEREL-PARTI
    tests/test_cast.cpp        # 3.7 P-LANCAST
  )
  target_link_libraries(lansrv_tests PRIVATE lansrv_core)
  target_compile_options(lansrv_tests PRIVATE ${LANSRV_FP_FLAGS})
  # the interim vectors (vectors/*.txt, app20/lansrv/vectors/gen) and stage 2's golden vectors, the F4 drift
  # contract shared with cargo test (net/blt2-net/tests/golden_lansrv.rs)
  target_compile_definitions(lansrv_tests PRIVATE LANSRV_VECTORS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/vectors"
                                                  LANSRV_APP20_DIR="${CMAKE_CURRENT_SOURCE_DIR}/.."
                                                  LANSRV_GOLDEN_DIR="${BLT2_ROOT}/net/blt2-net/tests/golden/lansrv"
                                                  LANSRV_RUST_GOLDEN_DIR="${BLT2_ROOT}/net/blt2-net/tests/golden")
  # the clock suite alone (R-3): a quick target for the Windows VM, where the full lansrv_tests takes an hour to compile
  add_executable(lansrv_clock_tests tests/main.cpp tests/test_clock.cpp)
  target_link_libraries(lansrv_clock_tests PRIVATE lansrv_core)
  target_compile_options(lansrv_clock_tests PRIVATE ${LANSRV_FP_FLAGS})
  foreach(s rng link dsseq autol lobby oda server relay slow voice voice_fuzz clock relay_fuzz lobby_fuzz seed replay_rec party_rec cast)
    add_test(NAME lansrv_${s} COMMAND lansrv_tests ${s})
  endforeach()
  if(WIN32)   # [3.7 X-ARAC, H-243] no cases of this suite on Windows (tests/main.cpp)
    set_tests_properties(lansrv_server PROPERTIES SKIP_RETURN_CODE 77)
  endif()
endif()

if(LANSRV_FUZZ)
  # libFuzzer over the voice hub and the B2V/1 decoders (tests/fuzz_voice.cpp); the sources it reaches are
  # instrumented through CMAKE_CXX_FLAGS (-fsanitize=fuzzer-no-link,...), the target links the fuzzer runtime
  add_executable(lansrv_voice_fuzzer tests/fuzz_voice.cpp)
  target_link_libraries(lansrv_voice_fuzzer PRIVATE lansrv_core)
  target_compile_options(lansrv_voice_fuzzer PRIVATE -fsanitize=fuzzer)
  target_link_options(lansrv_voice_fuzzer PRIVATE -fsanitize=fuzzer)
  # [SEC-4 r3] the LAN host's relay and lobby (tests/fuzz_net.cpp, net_fuzz_driver.h)
  foreach(t relay lobby)
    add_executable(lansrv_${t}_fuzzer tests/fuzz_net.cpp)
    target_link_libraries(lansrv_${t}_fuzzer PRIVATE lansrv_core)
    target_compile_options(lansrv_${t}_fuzzer PRIVATE -fsanitize=fuzzer)
    target_link_options(lansrv_${t}_fuzzer PRIVATE -fsanitize=fuzzer)
  endforeach()
  target_compile_definitions(lansrv_relay_fuzzer PRIVATE LANSRV_FZ_RELAY=1)
endif()
