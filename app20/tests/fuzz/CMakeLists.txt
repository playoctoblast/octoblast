# app20/tests/fuzz -- [SEC-4] the fuzz targets under libFuzzer + ASan + UBSan (docs/v35/SEC-4.md, SEC-1 report section 6).
#
# A project of its own, never part of the app build (tests/ is not an identity input). Configure it with the Homebrew
# LLVM that ships libFuzzer (no download):
#
#   cmake -S app20/tests/fuzz -B <build> -DCMAKE_BUILD_TYPE=RelWithDebInfo \
#         -DCMAKE_C_COMPILER=/opt/homebrew/opt/llvm/bin/clang -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm/bin/clang++ \
#         [-DBLT2_FUZZ_CORE=ON -DBLT2_MELONDS_DIR=<worktree>/melonDS-2.0]
#
# Built here:
#   fz_<name>       one libFuzzer binary per target of fz.h (tests/fuzz/fuzz_*.cpp); seed corpus: sec4_fuzz_san
#                   --write-seeds <dir> (synthetic inputs only)
#   sec4_fuzz_san   the seeded driver (fz_main.cpp) over every target, ASan + UBSan, no libFuzzer: the deterministic
#                   long mode (BLT2_FZ_ITERS / --secs); also ctest here (`ctest` in <build>, short)
#   fz_wm_station / fz_wm_layer_a, sec4_fuzz_san_wm_station / sec4_fuzz_san_wm_layer_a   layer A through its host API
#                   (fuzz_wm_layer_a.cpp): the clean station, and the old frozen layer only where wp2/net_src/wm_hle.cpp
#                   exists (run it with BLT2_FUZZ_ROM=<game ROM>)
#   fuzz_state      harness a (BLT2_FUZZ_CORE=ON): the savestate validator + the melonDS core (seeds: real or synthetic
#                   states, kept out of git)
#   fuzz_guest / guest_cases   [3.7 X-GUVENLIK] (BLT2_FUZZ_CORE=ON) the guest side of the core: random register writes,
#                   memory contents, geometry and guest programs, and one regression case per finding
#                   (docs/v37/X-GUVENLIK.md); -DBLT2_FUZZ_JIT=ON builds the recompiler in (BLT2_GUEST_JIT=1 runs it)
# Our own sources build with -fsanitize=...,address,undefined and UBSan does not recover (a finding is a crash). The
# melonDS core builds with ASan and the UBSan checks that mean memory (array bounds, null, unreachable) or a trap
# (division by zero): most of its arrays are members of one object, where ASan alone sees nothing. Its other UB
# (shifts, signed overflow, alignment) is not checked. What a guest program reaches is fixed in the core
# (wp2/patches/0007-...), what only a bad state reaches by a validator check (session/state_guard.cpp).
cmake_minimum_required(VERSION 3.20)
project(blt2_fuzz C CXX)
set(CMAKE_CXX_STANDARD 20)   # wm_net_codec.h / spect_link.h (app20 itself is C++17-clean under 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 99)

get_filename_component(APP20 ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
get_filename_component(NET_SRC ${APP20}/../wp2/net_src ABSOLUTE)
option(BLT2_FUZZ_CORE "build harness a (the savestate validator + the melonDS core)" OFF)
option(BLT2_FUZZ_JIT "build the core's recompiler in (fuzz_guest, guest_cases)" OFF)
option(BLT2_FUZZ_LIBFUZZER "build the libFuzzer binaries (needs a clang with libFuzzer)" ON)

set(SAN_OURS -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g)
set(SAN_LINK -fsanitize=address,undefined)
if(BLT2_FUZZ_LIBFUZZER)
  list(PREPEND SAN_OURS -fsanitize=fuzzer-no-link)
endif()
set(FZ_GOLDEN "${APP20}/../net/blt2-net/tests/golden")
find_package(Threads REQUIRED)

# zstd (vendored amalgamation), sanitized as ours: the replay reader hands it attacker bytes
add_library(fz_zstd STATIC ${APP20}/third_party/zstd/zstd.c)
target_include_directories(fz_zstd PUBLIC ${APP20}/third_party/zstd)
target_compile_options(fz_zstd PRIVATE -fsanitize=address -fno-omit-frame-pointer -g $<$<BOOL:${BLT2_FUZZ_LIBFUZZER}>:-fsanitize=fuzzer-no-link>)
target_link_libraries(fz_zstd PRIVATE Threads::Threads)

# libopus 1.6.1 (vendored), ASan: the voice target feeds it attacker packets
include(${APP20}/third_party/opus/opus_sources.cmake)
target_compile_options(blt2_opus PRIVATE -fsanitize=address -fno-omit-frame-pointer -g $<$<BOOL:${BLT2_FUZZ_LIBFUZZER}>:-fsanitize=fuzzer-no-link>)

# app/ + spect/lobby_spect.cpp (std only), sanitized; a static library, so each harness pulls only the objects it uses
file(GLOB_RECURSE FZ_APP_SOURCES CONFIGURE_DEPENDS ${APP20}/app/*.cpp)
add_library(fz_app STATIC ${FZ_APP_SOURCES} ${APP20}/spect/lobby_spect.cpp)
target_include_directories(fz_app PUBLIC ${APP20})
target_compile_options(fz_app PRIVATE ${SAN_OURS})
target_compile_options(fz_app PRIVATE -includecstdlib)   # speedtest.cpp uses std::atof without it (this libc++ is strict)
set_target_properties(fz_app PROPERTIES CXX_STANDARD 17)   # app/ is C++17 (path::u8string() as std::string)
target_link_libraries(fz_app PUBLIC fz_zstd Threads::Threads)

# the other code the targets reach: voice wire / jitter / Opus wrapper, SPLR, the session's std-only RAM readers, the
# Switch LDN advert, and wp2/net_src's codec, crypto and link (read in place, unchanged)
add_library(fz_rest STATIC ${APP20}/voice/wire.cpp ${APP20}/voice/crypto.cpp ${APP20}/voice/jitter.cpp ${APP20}/voice/codec.cpp
            ${APP20}/spect/splr.cpp ${APP20}/session/v22_ram.cpp ${APP20}/session/karne_ram.cpp ${APP20}/session/auto_walk.cpp
            ${APP20}/session/save_file.cpp ${APP20}/host/switch/ldn/ldn_advert.cpp ${APP20}/session/spect_link.cpp
            ${NET_SRC}/wm_net_codec.cpp ${NET_SRC}/wm_net_crypto.cpp ${NET_SRC}/wm_net_link.cpp ${NET_SRC}/sha1.cpp)
target_include_directories(fz_rest PUBLIC ${APP20} ${NET_SRC})
target_compile_options(fz_rest PRIVATE ${SAN_OURS})
target_link_libraries(fz_rest PUBLIC fz_app blt2_opus Threads::Threads)

set(FZ_TARGETS json utf8 replay splr voice lobby_chan guest_ram ldn_advert wm_codec wm_link spect_link server_replay)
set(FZ_SOURCES "")
foreach(t IN LISTS FZ_TARGETS)
  list(APPEND FZ_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/fuzz_${t}.cpp)
  if(BLT2_FUZZ_LIBFUZZER)
    add_executable(fz_${t} fuzz_${t}.cpp)
    target_compile_definitions(fz_${t} PRIVATE FZ_LIBFUZZER=1 FZ_GOLDEN_DIR="${FZ_GOLDEN}")
    target_include_directories(fz_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(fz_${t} PRIVATE ${SAN_OURS})
    target_link_options(fz_${t} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fz_${t} PRIVATE fz_rest)
  endif()
endforeach()

add_executable(sec4_fuzz_san fz_main.cpp ${FZ_SOURCES})
target_compile_definitions(sec4_fuzz_san PRIVATE FZ_GOLDEN_DIR="${FZ_GOLDEN}")
target_include_directories(sec4_fuzz_san PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(sec4_fuzz_san PRIVATE ${SAN_OURS})
target_link_options(sec4_fuzz_san PRIVATE ${SAN_LINK})
target_link_libraries(sec4_fuzz_san PRIVATE fz_rest)
enable_testing()
foreach(n lobby_json names replay splr voice lobby_chan guest_ram ldn_advert wm_codec wm_link spect_link server_replay)
  add_test(NAME sec4_fuzz_san_${n} COMMAND sec4_fuzz_san ${n})
  set_tests_properties(sec4_fuzz_san_${n} PROPERTIES ENVIRONMENT "BLT2_FZ_ITERS=20000;BLT2_FZ_CRASH_DIR=${CMAKE_BINARY_DIR}" TIMEOUT 900)
endforeach()

# [3.7 K-ARAC, SEC4-K9] layer A through its public entry points (fuzz_wm_layer_a.cpp; it stubs the runner and the core, so
# its programs stand alone): fz_wm_station / sec4_fuzz_san_wm_station = the clean station (always); fz_wm_layer_a /
# sec4_fuzz_san_wm_layer_a = the old, frozen layer A, only where wp2/net_src/wm_hle.cpp exists (owner's Mac), run with
# BLT2_FUZZ_ROM=<the game ROM>. The wmnet client (wm_net.cpp, wm_net_impair.cpp) is read in place, unchanged.
# (its own copy of the client: no app/ code, so these programs build even where fz_app does not)
add_library(fz_wmnet STATIC ${NET_SRC}/wm_net.cpp ${NET_SRC}/wm_net_impair.cpp ${NET_SRC}/wm_net_codec.cpp
            ${NET_SRC}/wm_net_crypto.cpp ${NET_SRC}/wm_net_link.cpp ${NET_SRC}/sha1.cpp)
target_include_directories(fz_wmnet PUBLIC ${NET_SRC})
target_compile_options(fz_wmnet PRIVATE ${SAN_OURS})
target_link_libraries(fz_wmnet PUBLIC Threads::Threads)
set(FZ_WMA_INC ${APP20} ${CMAKE_CURRENT_SOURCE_DIR} ${NET_SRC}/../shim ${NET_SRC} ${APP20}/session ${CMAKE_CURRENT_SOURCE_DIR}/wm_layer_a)
file(GLOB FZ_STATION_SOURCES CONFIGURE_DEPENDS ${NET_SRC}/../net_src_clean/station*.cpp)
set(FZ_WMA_LAYERS station)
if(EXISTS ${NET_SRC}/wm_hle.cpp AND EXISTS ${NET_SRC}/wm_hle.h)
  list(APPEND FZ_WMA_LAYERS layer_a)
endif()
foreach(l IN LISTS FZ_WMA_LAYERS)
  if(l STREQUAL "station")
    set(_src ${FZ_STATION_SOURCES})
    set(_def BLT2_WM_LAYER_CLEAN=1)
  else()
    set(_src ${NET_SRC}/wm_hle.cpp)
    set(_def BLT2_WM_LAYER_OLD=1)
  endif()
  set(_bins sec4_fuzz_san_wm_${l})
  add_executable(sec4_fuzz_san_wm_${l} fz_main.cpp fuzz_wm_layer_a.cpp ${_src})
  target_link_options(sec4_fuzz_san_wm_${l} PRIVATE ${SAN_LINK})
  if(BLT2_FUZZ_LIBFUZZER)
    add_executable(fz_wm_${l} fuzz_wm_layer_a.cpp ${_src})
    target_compile_definitions(fz_wm_${l} PRIVATE FZ_LIBFUZZER=1)
    target_link_options(fz_wm_${l} PRIVATE -fsanitize=fuzzer,address,undefined)
    list(APPEND _bins fz_wm_${l})
  endif()
  foreach(b IN LISTS _bins)
    target_compile_definitions(${b} PRIVATE ${_def})
    target_include_directories(${b} PRIVATE ${FZ_WMA_INC} ${NET_SRC}/../net_src_clean)
    target_compile_options(${b} PRIVATE ${SAN_OURS})
    target_link_libraries(${b} PRIVATE fz_wmnet)
  endforeach()
endforeach()
add_test(NAME sec4_fuzz_san_wm_station COMMAND sec4_fuzz_san_wm_station wm_station)
set_tests_properties(sec4_fuzz_san_wm_station PROPERTIES ENVIRONMENT "BLT2_FZ_ITERS=2000;BLT2_FZ_CRASH_DIR=${CMAKE_BINARY_DIR}" TIMEOUT 900)

if(BLT2_FUZZ_CORE)
  set(BLT2_MELONDS_DIR "${APP20}/../melonDS-2.0" CACHE PATH "melonDS 906e9eb + wp2/patches (tools/repo/fetch_core.sh)")
  set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
  set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
  set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
  set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
  set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
  # the interpreter: seeds load on it (the play gates do the same); BLT2_FUZZ_JIT for the guest harness
  set(ENABLE_JIT ${BLT2_FUZZ_JIT} CACHE BOOL "" FORCE)
  set(MELONDS_MACOS_X64_JIT OFF CACHE BOOL "" FORCE)
  add_subdirectory(${BLT2_MELONDS_DIR} melonds EXCLUDE_FROM_ALL)
  set(SAN_CORE -fsanitize=address,bounds,null,integer-divide-by-zero,unreachable,return
      -fno-sanitize-recover=bounds,null,integer-divide-by-zero,unreachable,return -fstrict-flex-arrays=3 -fno-omit-frame-pointer -g
      "SHELL:-mllvm -asan-instrument-dynamic-allocas=1"   # the recompiler's per-block arrays are sized at run time
      -ftrivial-auto-var-init=pattern)   # a local the core did not set is seen in the console (abort_value)
  target_compile_options(core PRIVATE ${SAN_CORE} $<$<BOOL:${BLT2_FUZZ_LIBFUZZER}>:-fsanitize=fuzzer-no-link>)
  # Homebrew LLVM's newer libc++ no longer pulls <algorithm> in transitively (FreeBIOS.cpp std::copy): force-include it
  # rather than patch the core
  target_compile_options(core PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-includealgorithm -includecstdlib>)
  add_executable(fuzz_state fuzz_state.cpp ${APP20}/session/state_guard.cpp ${APP20}/session/durum_box.cpp ${APP20}/session/platform_runner.cpp
                 ${APP20}/session/save_file.cpp)
  target_include_directories(fuzz_state PRIVATE ${APP20}/session)
  target_compile_options(fuzz_state PRIVATE ${SAN_OURS})
  target_link_options(fuzz_state PRIVATE -fsanitize=fuzzer,address,undefined)   # libFuzzer only
  target_link_libraries(fuzz_state PRIVATE core fz_app Threads::Threads)

  # [3.7 X-GUVENLIK] the guest side of the core
  foreach(t fuzz_guest guest_cases)
    add_executable(${t} fuzz_guest.cpp ${APP20}/session/state_guard.cpp ${APP20}/session/durum_box.cpp ${APP20}/session/platform_runner.cpp ${APP20}/session/save_file.cpp)
    target_include_directories(${t} PRIVATE ${APP20}/session ${CMAKE_CURRENT_SOURCE_DIR} ${BLT2_MELONDS_DIR}/src)
    # the harness's own checks read private members; the core's null / bounds checks are repeated in its headers
    target_compile_options(${t} PRIVATE ${SAN_CORE} -fno-access-control $<$<BOOL:${BLT2_FUZZ_LIBFUZZER}>:-fsanitize=fuzzer-no-link>)
    target_link_libraries(${t} PRIVATE core fz_app Threads::Threads)
  endforeach()
  target_link_options(fuzz_guest PRIVATE -fsanitize=fuzzer,address,undefined)
  target_compile_definitions(guest_cases PRIVATE GUEST_CASES_MAIN=1)
  target_link_options(guest_cases PRIVATE ${SAN_LINK})
  set(GUEST_CASES wifi_tx_wep wifi_tx_slot_end wifi_port_mirror wifi_rx_cursor wifi_busy_no_slot wifi_ap_length wifi_reply_length
      wifi_rx_time clip_vertex_count clip_divider toon_index spu_fifo_format spu_capture_format capture_wrap spu_empty_frame frame_never_ends state_fields state_code code_word_end abort_value)
  if(BLT2_FUZZ_JIT)
    list(APPEND GUEST_CASES jit_static_address jit_address_ranges jit_call_chain jit_region_end jit_literal_elsewhere jit_block_list jit_block_size
         jit_restore_cpu jit_restore_state jit_state_pc jit_odd_pc jit_itcm_off jit_itcm_end jit_dtcm_over_code jit_remap_retired jit_remap_window)
  endif()
  # local tool: real containers against the header rules and the state validator (no fixture: they are ROM-derived)
  add_executable(state_check state_check.cpp ${APP20}/session/state_guard.cpp ${APP20}/session/durum_box.cpp ${APP20}/session/platform_runner.cpp ${APP20}/session/save_file.cpp)
  target_include_directories(state_check PRIVATE ${APP20}/session)
  target_compile_options(state_check PRIVATE ${SAN_OURS})
  target_link_options(state_check PRIVATE ${SAN_LINK})
  target_link_libraries(state_check PRIVATE core fz_app Threads::Threads)
  foreach(c IN LISTS GUEST_CASES)
    add_test(NAME guest_${c} COMMAND guest_cases ${c})
    set_tests_properties(guest_${c} PROPERTIES TIMEOUT 600)
  endforeach()
endif()

# the corpus tool (a normal program, ASan only)
add_executable(fuzz_seed_extract fuzz_seed_extract.cpp)
target_compile_options(fuzz_seed_extract PRIVATE -fsanitize=address -g)
target_link_options(fuzz_seed_extract PRIVATE -fsanitize=address)
target_link_libraries(fuzz_seed_extract PRIVATE fz_app)
