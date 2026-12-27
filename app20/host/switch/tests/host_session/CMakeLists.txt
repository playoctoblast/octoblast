# app20/host/switch/tests/host_session -- the Switch app's SESSION side built for the desk (Switch B2, docs/SWITCH_B2.md).
#
# The NRO's session code, unchanged and with the NRO's settings: app20/session/*.cpp with the Switch forks
# (session/switch/*.cpp instead of save_file.cpp / sdl_io.cpp), the frozen wp2/net_src (layer A/C, wmnet), the Switch
# core tree switch20/melonDS-sw (906e9eb + wp2 0001-0004 + switch20 0003-0005, verified by switch_identity.cmake) and the
# Switch's generated identity header (switch_identity.cmake + switch_room_class.cmake, the B2 room class). The host is
# app20/tests/session_host/main_cli_only.cpp: `blt2_switch_session_host --print-identity [--engine jit|interp]` prints
# the identity a Switch room station presents, and the blt2_runner command line runs a station in a relay room
# (NDS_WM_BACKEND=net ...), the way the flow tools drive the desktop runner.
#
# What it is for: tools/check_room_identity.sh (the Switch room identity equals the desktop's) and the host-side join test
# (a Switch-session station in a 127.0.0.1 relay room with a desktop station). What it is not: the console. libnx, the
# Switch's JIT code-memory path, Horizon sockets and the NRO's host (main_switch.cpp) are not in it; on macOS the A64 JIT
# runs with FastMemory off, as on the Switch.
#
#   cmake -S app20/host/switch/tests/host_session -B _b2/host-session -DCMAKE_BUILD_TYPE=Release
#   cmake --build _b2/host-session -j4
#
# WM layers as the NRO build: clean by default (wp2/net_src_clean), -DBLT2_WM_LAYER=old for the derived files. Needs the
# switch20/melonDS-sw checkout and Homebrew SDL2 (old layers: the owner's Mac).
cmake_minimum_required(VERSION 3.16)
project(blt2_switch_session_host C CXX ASM)

get_filename_component(BLT2_APP20_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
get_filename_component(BLT2_REPO_ROOT "${BLT2_APP20_DIR}/.." ABSOLUTE)
set(BLT2_SW_HOST_DIR "${BLT2_APP20_DIR}/host/switch")
set(WP2_DIR "${BLT2_REPO_ROOT}/wp2")
set(WP2_NET_DIR "${WP2_DIR}/net_src")
# [3.7 X-ARAC, NK-5] BLT2_WM_LAYER, as the NRO build (host/switch/CMakeLists.txt): without it this build always took the old
# layers, so its identity never matched a clean desktop build and check_room_identity.sh --switch-bin failed
set(_blt2_wm_default clean)
if(EXISTS "${BLT2_REPO_ROOT}/tools/pkg/wm_layer.sh")
  file(STRINGS "${BLT2_REPO_ROOT}/tools/pkg/wm_layer.sh" _blt2_wm_line REGEX "^BLT2_WM_LAYER_DEFAULT=(old|clean)$" LIMIT_COUNT 1)
  if(_blt2_wm_line)
    string(REGEX REPLACE "^BLT2_WM_LAYER_DEFAULT=" "" _blt2_wm_default "${_blt2_wm_line}")
  endif()
endif()
set(BLT2_WM_LAYER "${_blt2_wm_default}" CACHE STRING "WM layers A/C: old (the derived files, owner's Mac) | clean (wp2/net_src_clean)")
set_property(CACHE BLT2_WM_LAYER PROPERTY STRINGS old clean)
if(NOT BLT2_WM_LAYER MATCHES "^(old|clean)$")
  message(FATAL_ERROR "BLT2_WM_LAYER must be old or clean (got '${BLT2_WM_LAYER}')")
endif()
message(STATUS "[blt2][switch-host] WM layers ${BLT2_WM_LAYER}")
if(BLT2_WM_LAYER STREQUAL "old")
  foreach(_needed "${WP2_NET_DIR}/wm_hle.cpp" "${WP2_NET_DIR}/wm_hle.h" "${WP2_NET_DIR}/wm_ds_hle.cpp")
    if(NOT EXISTS "${_needed}")
      message(FATAL_ERROR "${_needed} is missing: the old WM layers build on the owner's Mac only")
    endif()
  endforeach()
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# identity: the NRO's generator (core guard, Switch build identity, B2 room class)
set(BLT2_SW_REPO_ROOT "${BLT2_REPO_ROOT}")
set(BLT2_SW_CORE_DIR "${BLT2_REPO_ROOT}/switch20/melonDS-sw")
set(BLT2_SW_GL OFF)
set(BLT2_SW_ID_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
include("${BLT2_SW_HOST_DIR}/switch_identity.cmake")

# the Switch core tree, as the NRO build configures it (no LTO, no GDB stub, no GL, JIT on)
set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
set(ENABLE_JIT ON CACHE BOOL "" FORCE)
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
add_subdirectory("${BLT2_SW_CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/melonDS-sw" EXCLUDE_FROM_ALL)
target_compile_options(core PRIVATE -w)
if(TARGET teakra)
  target_compile_options(teakra PRIVATE -w)
endif()

find_package(Threads REQUIRED)
find_package(SDL2 CONFIG REQUIRED)

# [T-CILA2 MT-6] the vendored zstd, as the NRO build has it (host/switch/CMakeLists.txt): session/durum_box.cpp includes "zstd.h"
# (the round-start state container); the core's own link to a system zstd is replaced by it, one zstd in the program
add_library(blt2_zstd STATIC "${BLT2_APP20_DIR}/third_party/zstd/zstd.c")
target_include_directories(blt2_zstd PUBLIC "${BLT2_APP20_DIR}/third_party/zstd")
target_compile_options(blt2_zstd PRIVATE -w)
target_link_libraries(blt2_zstd PRIVATE Threads::Threads)
get_target_property(_core_libs core INTERFACE_LINK_LIBRARIES)
if(_core_libs)
  list(REMOVE_ITEM _core_libs zstd)
  set_target_properties(core PROPERTIES INTERFACE_LINK_LIBRARIES "${_core_libs}")
endif()
target_link_libraries(core PUBLIC blt2_zstd)

add_library(blt2_wmnet STATIC "${WP2_NET_DIR}/wm_net.cpp" "${WP2_NET_DIR}/wm_net_codec.cpp" "${WP2_NET_DIR}/wm_net_crypto.cpp"
            "${WP2_NET_DIR}/wm_net_impair.cpp" "${WP2_NET_DIR}/wm_net_link.cpp")
target_include_directories(blt2_wmnet PUBLIC "${WP2_NET_DIR}")
target_link_libraries(blt2_wmnet PUBLIC Threads::Threads)
set_target_properties(blt2_wmnet PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)

# the NRO's session list (host/switch/CMakeLists.txt): session/*.cpp without the two forked files and the cloud stub,
# plus session/switch/*.cpp
file(GLOB _sess CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/session/*.cpp")
list(FILTER _sess EXCLUDE REGEX "/(save_file|sdl_io|session_stub)\\.cpp$")
file(GLOB _sess_sw CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/session/switch/*.cpp")
list(SORT _sess)
list(SORT _sess_sw)
if(BLT2_WM_LAYER STREQUAL "clean")
  file(GLOB _wm_sources CONFIGURE_DEPENDS "${WP2_DIR}/net_src_clean/*.cpp")
else()
  set(_wm_sources "${WP2_NET_DIR}/wm_hle.cpp" "${WP2_NET_DIR}/wm_ds_hle.cpp")
endif()
add_library(blt2_session STATIC ${_sess} ${_sess_sw} ${_wm_sources}
            "${WP2_NET_DIR}/sha1.cpp"
            "${BLT2_APP20_DIR}/spect/splr.cpp")   # [SEY-8] session/spect_link.cpp's decoder (CORE-35: did not link)
target_compile_definitions(blt2_session PRIVATE BLT2_IDENTITY_SCOPE="R")
if(BLT2_SW_ROOM_MEMBER)
  target_compile_definitions(blt2_session PRIVATE BLT2_ENGINE_POLICY_LOCKSTEP=1)
endif()
target_include_directories(blt2_session PUBLIC "${BLT2_APP20_DIR}"
                           PRIVATE "${WP2_DIR}/shim" "${WP2_NET_DIR}" "${BLT2_APP20_DIR}/session" "${BLT2_SW_ID_GEN_DIR}")
if(BLT2_WM_LAYER STREQUAL "clean")
  target_compile_definitions(blt2_session PRIVATE BLT2_WM_LAYER_CLEAN=1 BLT2_LAYERC_REPLAY=1)
  target_include_directories(blt2_session PRIVATE "${WP2_DIR}/net_src_clean")
endif()
target_include_directories(blt2_session SYSTEM PRIVATE "${BLT2_SW_CORE_DIR}/src")
target_link_libraries(blt2_session PUBLIC core blt2_wmnet SDL2::SDL2)
set_target_properties(blt2_session PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)

add_executable(blt2_switch_session_host "${BLT2_APP20_DIR}/tests/session_host/main_cli_only.cpp")
target_link_libraries(blt2_switch_session_host PRIVATE blt2_session)
set_target_properties(blt2_switch_session_host PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# [v3.1 SWBOOT] (docs/v31/w1_SWBOOT.md): the match start of this session code on the desk -- construct and boot times, the
# zero window as the NRO opens it (replaced global operator new = the NRO's link wraps), and whether a second session of a
# run (recycled heap, the ROM bytes of the RomCache) is the fresh-process session: frame and RAM digests.
add_executable(blt2_switch_swboot_det swboot_det.cpp "${BLT2_SW_HOST_DIR}/session_zero_alloc.cpp" "${BLT2_SW_HOST_DIR}/swboot.cpp")
target_include_directories(blt2_switch_swboot_det PRIVATE "${BLT2_SW_HOST_DIR}")
target_compile_definitions(blt2_switch_swboot_det PRIVATE BLT2_SWBOOT_SHA1=1)
target_link_libraries(blt2_switch_swboot_det PRIVATE blt2_session)
set_target_properties(blt2_switch_swboot_det PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
