# app20/spect: the apps' SPLR v1 decoder (SEY-6, docs/v31/SEY_PROTOCOL.md §7) and its tests. A standalone CMake
# project like app20/lansrv: outside the network identity scope (app20/cmake/blt2_app.cmake hashes
# app20/{session,host,app} only) and not added to the app build here (app20/CMakeLists.txt is itself an identity
# input); SEY-8's spectator session compiles spect/splr.cpp into the apps.
#
#   cmake -S app20/spect -B <build> -DCMAKE_BUILD_TYPE=Release && cmake --build <build> -j8 && ctest --test-dir <build>
#
# libFuzzer + ASan/UBSan (Homebrew LLVM; Apple clang has no libFuzzer): configure a second build dir with
#   -DCMAKE_CXX_COMPILER=/opt/homebrew/opt/llvm/bin/clang++ -DSPLR_FUZZ=ON -DSPLR_SANITIZE=ON
# then run <build>/splr_fuzz -runs=N (or -max_total_time=S) <corpus dir>.
cmake_minimum_required(VERSION 3.16)
project(blt2_spect LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "build type" FORCE)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SPLR_FUZZ "Build the libFuzzer target splr_fuzz (clang with -fsanitize=fuzzer)" OFF)
option(SPLR_SANITIZE "Build everything with -fsanitize=address,undefined" OFF)

get_filename_component(BLT2_APP20 ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
get_filename_component(BLT2_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../.. ABSOLUTE)
set(SPLR_VECTORS ${BLT2_ROOT}/net/blt2-net/tests/golden/splr_v1_vectors.txt)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(SPLR_WARN -Wall -Wextra -Wconversion -Wno-sign-conversion)
endif()
if(SPLR_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(blt2_splr STATIC splr.cpp)
target_include_directories(blt2_splr PUBLIC ${BLT2_APP20})
target_compile_options(blt2_splr PRIVATE ${SPLR_WARN})

# the tests take SHA-256 from app20/voice (read-only, std only)
add_executable(splr_tests tests/splr_tests.cpp ${BLT2_APP20}/voice/crypto.cpp)
target_link_libraries(splr_tests PRIVATE blt2_splr)

enable_testing()
add_test(NAME splr_vectors COMMAND splr_tests vectors ${SPLR_VECTORS})
add_test(NAME splr_strict COMMAND splr_tests strict)
add_test(NAME splr_random COMMAND splr_tests random ${SPLR_VECTORS} 200000 1)

# SEY-7: the client codec of the lobby's spectator lines (docs/v35/SEY-7.md). Uses app/json.cpp (std only) read-only; the
# "compat" target additionally compiles the app codec, app/lobby_proto.cpp, read-only, to show it reads the same
# golden lines. Both are standalone: no file of app20/{session,host,app} changes, so the room identity does not.
set(LOBBY_SPECT_GOLDEN ${BLT2_ROOT}/net/blt2-net/tests/golden/lobby_spect.txt)
add_library(blt2_lobby_spect STATIC lobby_spect.cpp ${BLT2_APP20}/app/json.cpp)
target_include_directories(blt2_lobby_spect PUBLIC ${BLT2_APP20})
target_compile_options(blt2_lobby_spect PRIVATE ${SPLR_WARN})
add_executable(lobby_spect_tests tests/lobby_spect_tests.cpp)
target_link_libraries(lobby_spect_tests PRIVATE blt2_lobby_spect)
add_executable(lobby_spect_compat tests/lobby_spect_tests.cpp ${BLT2_APP20}/app/lobby_proto.cpp)
target_compile_definitions(lobby_spect_compat PRIVATE BLT2_WITH_LOBBY_PROTO)
target_include_directories(lobby_spect_compat PRIVATE ${BLT2_APP20})
target_link_libraries(lobby_spect_compat PRIVATE blt2_lobby_spect)
add_test(NAME lobby_spect_golden COMMAND lobby_spect_tests golden ${LOBBY_SPECT_GOLDEN})
add_test(NAME lobby_spect_unit COMMAND lobby_spect_tests unit)
add_test(NAME lobby_spect_compat COMMAND lobby_spect_compat compat ${LOBBY_SPECT_GOLDEN})

if(SPLR_FUZZ)
  add_executable(splr_fuzz tests/splr_fuzz.cpp splr.cpp)
  target_include_directories(splr_fuzz PRIVATE ${BLT2_APP20})
  target_compile_options(splr_fuzz PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -g)
  target_link_options(splr_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
endif()
