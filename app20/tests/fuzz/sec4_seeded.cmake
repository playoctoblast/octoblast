# app20/tests/fuzz/sec4_seeded.cmake -- [SEC-4 r3] the seeded fuzz targets in the app's test build (docs/v35/SEC-4.md).
# Included from app20/CMakeLists.txt when BLT2_BUILD_TESTS is on. One program, sec4_fuzz, holds every target of
# tests/fuzz/fuzz_*.cpp that the build can link (the same files are the libFuzzer targets of tests/fuzz/CMakeLists.txt);
# each target is one ctest, sec4_fuzz_<name>, a fixed seed and BLT2_FZ_ITERS inputs (default below). The long mode is
# the same program with a larger BLT2_FZ_ITERS or --secs, preferably in a sanitizer build (-DBLT2_FZ_SANITIZE=ON).
set(BLT2_FZ_ITERS_CTEST "20000" CACHE STRING "inputs per target in the sec4_fuzz ctests")
option(BLT2_FZ_SANITIZE "build sec4_fuzz with ASan + UBSan (clang / gcc; not MSVC)" OFF)

set(_fz ${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz)
set(_fz_sources ${_fz}/fz_main.cpp ${_fz}/fuzz_json.cpp ${_fz}/fuzz_utf8.cpp ${_fz}/fuzz_replay.cpp ${_fz}/fuzz_splr.cpp
    ${_fz}/fuzz_voice.cpp ${_fz}/fuzz_lobby_chan.cpp ${_fz}/fuzz_guest_ram.cpp ${_fz}/fuzz_ldn_advert.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/spect/splr.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/session/v22_ram.cpp ${CMAKE_CURRENT_SOURCE_DIR}/session/karne_ram.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/session/auto_walk.cpp ${CMAKE_CURRENT_SOURCE_DIR}/session/save_file.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/host/switch/ldn/ldn_advert.cpp)
set(_fz_names lobby_json names replay splr voice lobby_chan guest_ram ldn_advert)
set(_fz_net ${CMAKE_CURRENT_SOURCE_DIR}/../wp2/net_src)
if(TARGET blt2_wmnet)   # the stub build's (or the real app's) wmnet: wm_codec and the spectator lane's records
  list(APPEND _fz_sources ${_fz}/fuzz_wm_codec.cpp ${_fz}/fuzz_wm_link.cpp ${_fz}/fuzz_spect_link.cpp ${_fz}/fuzz_server_replay.cpp ${CMAKE_CURRENT_SOURCE_DIR}/session/spect_link.cpp
       ${_fz_net}/sha1.cpp)
  list(APPEND _fz_names wm_codec wm_link spect_link server_replay)
endif()
add_executable(sec4_fuzz ${_fz_sources})
target_include_directories(sec4_fuzz PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${_fz})
target_compile_definitions(sec4_fuzz PRIVATE FZ_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../net/blt2-net/tests/golden")
target_link_libraries(sec4_fuzz PRIVATE blt2_voice blt2_app)
if(TARGET blt2_wmnet)
  target_include_directories(sec4_fuzz PRIVATE ${_fz_net})
  target_link_libraries(sec4_fuzz PRIVATE blt2_wmnet)
endif()
set_target_properties(sec4_fuzz PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)   # wm_net_codec.h / spect_link.h
if(BLT2_FZ_SANITIZE AND NOT MSVC)
  target_compile_options(sec4_fuzz PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
  target_link_options(sec4_fuzz PRIVATE -fsanitize=address,undefined)
endif()
foreach(_n IN LISTS _fz_names)
  add_test(NAME sec4_fuzz_${_n} COMMAND sec4_fuzz ${_n})
  set_tests_properties(sec4_fuzz_${_n} PROPERTIES ENVIRONMENT "BLT2_FZ_ITERS=${BLT2_FZ_ITERS_CTEST};BLT2_FZ_CRASH_DIR=${CMAKE_BINARY_DIR}"
                       TIMEOUT 600)
endforeach()

# [3.7 K-ARAC, SEC4-K9] layer A driven through its public entry points (tests/fuzz/fuzz_wm_layer_a.cpp). Programs of their
# own: the file stubs the runner and the core, so it cannot join sec4_fuzz.
#   sec4_fuzz_wm_station  the clean station (wp2/net_src_clean), the shipping layer; always, with ctest sec4_fuzz_wm_station
#   sec4_fuzz_wm_layer_a  the old, frozen layer A (wp2/net_src/wm_hle.cpp): only where that file exists (owner's Mac);
#                         its ctest only when BLT2_FUZZ_ROM names the game ROM (the layer refuses to configure without it)
set(BLT2_FZ_ITERS_WMA_CTEST "3000" CACHE STRING "inputs per run in the sec4_fuzz_wm_* ctests")
set(BLT2_FUZZ_ROM "" CACHE FILEPATH "the game ROM for ctest sec4_fuzz_wm_layer_a (owner's Mac; empty = no ctest)")
if(TARGET blt2_wmnet)
  set(_fz_wma_inc ${CMAKE_CURRENT_SOURCE_DIR} ${_fz} ${_fz_net}/../shim ${_fz_net} ${CMAKE_CURRENT_SOURCE_DIR}/session
      ${_fz}/wm_layer_a)
  set(_fz_wma_targets "")
  file(GLOB _fz_station CONFIGURE_DEPENDS ${_fz_net}/../net_src_clean/station*.cpp)
  if(_fz_station)   # a staged tree without wp2/net_src_clean (the VM's stub tree) simply has no such program
    add_executable(sec4_fuzz_wm_station ${_fz}/fz_main.cpp ${_fz}/fuzz_wm_layer_a.cpp ${_fz_station} ${_fz_net}/sha1.cpp)
    target_compile_definitions(sec4_fuzz_wm_station PRIVATE BLT2_WM_LAYER_CLEAN=1)
    target_include_directories(sec4_fuzz_wm_station PRIVATE ${_fz_wma_inc} ${_fz_net}/../net_src_clean)
    list(APPEND _fz_wma_targets sec4_fuzz_wm_station)
    add_test(NAME sec4_fuzz_wm_station COMMAND sec4_fuzz_wm_station wm_station)
    set_tests_properties(sec4_fuzz_wm_station PROPERTIES
                         ENVIRONMENT "BLT2_FZ_ITERS=${BLT2_FZ_ITERS_WMA_CTEST};BLT2_FZ_CRASH_DIR=${CMAKE_BINARY_DIR}" TIMEOUT 900)
  endif()
  if(EXISTS ${_fz_net}/wm_hle.cpp AND EXISTS ${_fz_net}/wm_hle.h)
    add_executable(sec4_fuzz_wm_layer_a ${_fz}/fz_main.cpp ${_fz}/fuzz_wm_layer_a.cpp ${_fz_net}/wm_hle.cpp ${_fz_net}/sha1.cpp)
    target_include_directories(sec4_fuzz_wm_layer_a PRIVATE ${_fz_wma_inc})
    list(APPEND _fz_wma_targets sec4_fuzz_wm_layer_a)
    if(BLT2_FUZZ_ROM AND EXISTS "${BLT2_FUZZ_ROM}")
      add_test(NAME sec4_fuzz_wm_layer_a COMMAND sec4_fuzz_wm_layer_a wm_layer_a)
      set_tests_properties(sec4_fuzz_wm_layer_a PROPERTIES
                           ENVIRONMENT "BLT2_FZ_ITERS=${BLT2_FZ_ITERS_WMA_CTEST};BLT2_FZ_CRASH_DIR=${CMAKE_BINARY_DIR};BLT2_FUZZ_ROM=${BLT2_FUZZ_ROM}"
                           TIMEOUT 900)
    endif()
  endif()
  foreach(_t IN LISTS _fz_wma_targets)
    target_link_libraries(${_t} PRIVATE blt2_wmnet)
    set_target_properties(${_t} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(BLT2_FZ_SANITIZE AND NOT MSVC)
      target_compile_options(${_t} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
      target_link_options(${_t} PRIVATE -fsanitize=address,undefined)
    endif()
  endforeach()
endif()
