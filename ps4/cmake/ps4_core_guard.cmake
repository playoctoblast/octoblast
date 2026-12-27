# ps4/cmake/ps4_core_guard.cmake -- PS4-6: the core guard of the PS4 app build, and the PS4 BUILD identity (PS4-7: logs only).
#
# THE CORE GUARD (same rules as app20/host/switch/switch_identity.cmake and wp2/cmake/blt2_identity.cmake):
#   PS4_CORE_DIR must be a git checkout of melonDS at 906e9ebb27da8c6a715cd7abab4abfe8a8d29427 whose working tree is
#   EXACTLY that commit + wp2/patches/*.patch + ps4/patches/*.patch applied in name order (ps4/tools/prepare_jit_core.sh makes
#   it), no other change, no untracked file under src/, CMakeLists.txt, cmake/. Anything else is a FATAL_ERROR.
#
# THE BUILD IDENTITY (PS4_BUILD_IDENTITY): a hash over the PS4 file set below under policy "strict", as the Switch's
# BLT2_SWITCH_BUILD_IDENTITY. PS4-7: it is the ROOM identity only when the PS4 is not a room-class member (fail closed:
# ps4_room_class.cmake); otherwise it is logged next to the room identity. The headers (blt2_static_identity.h,
# blt2_sim_identity.h) are written by ps4_identity.cmake, which includes this file first.
#
# Inputs: PS4_REPO, PS4_CORE_DIR, PS4_ID_GEN_DIR, PS4_CHANNEL (test | live).
# Outputs: PS4_CORE_COMMIT_SHORT, PS4_CORE_PATCHES (the series, absolute paths), PS4_BUILD_IDENTITY (64 hex), PS4_BUILD_FILES,
#   PS4_CORE_HEAD, PS4_CORE_VERIFIED, PS4_OWN_PATCHES (ps4/patches, absolute), PS4_OWN_FILES (ps4 sources/headers/CMake, absolute).
set(PS4_EXPECTED_CORE_COMMIT "906e9ebb27da8c6a715cd7abab4abfe8a8d29427")

file(GLOB _ps4_wp2_patches CONFIGURE_DEPENDS "${PS4_REPO}/wp2/patches/*.patch")
list(SORT _ps4_wp2_patches)
file(GLOB _ps4_ps4_patches CONFIGURE_DEPENDS "${PS4_REPO}/ps4/patches/*.patch")
list(SORT _ps4_ps4_patches)
if(NOT _ps4_wp2_patches OR NOT _ps4_ps4_patches)
  message(FATAL_ERROR "[blt2][ps4-id] core patches missing under wp2/patches or ps4/patches")
endif()
set(PS4_CORE_PATCHES ${_ps4_wp2_patches} ${_ps4_ps4_patches})

if(NOT EXISTS "${PS4_CORE_DIR}/.git")
  message(FATAL_ERROR "[blt2][ps4-id] PS4 core checkout missing at ${PS4_CORE_DIR}.\nRun: ps4/tools/prepare_jit_core.sh")
endif()
find_package(Git QUIET)
if(NOT GIT_FOUND)
  message(FATAL_ERROR "[blt2][ps4-id] git is required to verify the PS4 core checkout")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PS4_CORE_DIR}" rev-parse HEAD
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "[blt2][ps4-id] git rev-parse HEAD failed in ${PS4_CORE_DIR}")
endif()
if(NOT _head STREQUAL "${PS4_EXPECTED_CORE_COMMIT}")
  message(FATAL_ERROR "[blt2][ps4-id] PS4 core HEAD mismatch in ${PS4_CORE_DIR}:\n  expected: ${PS4_EXPECTED_CORE_COMMIT}\n  actual:   ${_head}")
endif()
foreach(_p IN LISTS PS4_CORE_PATCHES)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_p}")
endforeach()

set(_idx "${CMAKE_BINARY_DIR}/CMakeFiles/blt2_ps4_core_verify.index")
file(REMOVE "${_idx}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_idx}" "${GIT_EXECUTABLE}" -C "${PS4_CORE_DIR}" read-tree HEAD
                RESULT_VARIABLE _rc ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0)
  file(REMOVE "${_idx}")
  message(FATAL_ERROR "[blt2][ps4-id] git read-tree failed: ${_err}")
endif()
foreach(_p IN LISTS PS4_CORE_PATCHES)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_idx}" "${GIT_EXECUTABLE}" -C "${PS4_CORE_DIR}" apply --cached "${_p}"
                  RESULT_VARIABLE _rc ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    file(REMOVE "${_idx}")
    message(FATAL_ERROR "[blt2][ps4-id] failed to stage expected patch ${_p} onto HEAD:\n${_err}")
  endif()
endforeach()
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_idx}" "${GIT_EXECUTABLE}" -C "${PS4_CORE_DIR}" diff --name-only
                RESULT_VARIABLE _rc OUTPUT_VARIABLE _wt OUTPUT_STRIP_TRAILING_WHITESPACE)
file(REMOVE "${_idx}")
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "[blt2][ps4-id] git diff against the expected patch state failed")
endif()
if(NOT _wt STREQUAL "")
  message(FATAL_ERROR "[blt2][ps4-id] ${PS4_CORE_DIR} working tree differs from 906e9eb + the expected patch series "
                      "(ps4/tools/prepare_jit_core.sh):\n${_wt}\nRemove it and run ps4/tools/prepare_jit_core.sh.")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PS4_CORE_DIR}" status --porcelain --untracked-files=normal -- src CMakeLists.txt cmake
                OUTPUT_VARIABLE _st)
string(FIND "${_st}" "?? " _untracked)
if(NOT _untracked EQUAL -1)
  message(FATAL_ERROR "[blt2][ps4-id] untracked files present in ${PS4_CORE_DIR}:\n${_st}")
endif()
string(SUBSTRING "${_head}" 0 7 _short)
set(PS4_CORE_COMMIT_SHORT "${_short}+ps4")
list(LENGTH PS4_CORE_PATCHES _npatch)

# the PS4 build identity (strict): the PS4 file set (core series, frozen network layer, shim, the shared session/app code
# without the Switch-only directories, and this port's own sources, headers, patches and CMake)
file(GLOB _net CONFIGURE_DEPENDS "${PS4_REPO}/wp2/net_src/*.cpp" "${PS4_REPO}/wp2/net_src/*.h")
if(BLT2_WM_LAYER STREQUAL "clean")   # [CLEAN-TAK-1] the clean layers instead of the derived files (as the desktop identity)
  list(FILTER _net EXCLUDE REGEX "/wm_(hle|ds_hle)\\.(cpp|h)$")
  file(GLOB _net_clean CONFIGURE_DEPENDS "${PS4_REPO}/wp2/net_src_clean/*.cpp" "${PS4_REPO}/wp2/net_src_clean/*.h")
  list(APPEND _net ${_net_clean})
endif()
file(GLOB _shim CONFIGURE_DEPENDS "${PS4_REPO}/wp2/shim/*.h")
file(GLOB _sess CONFIGURE_DEPENDS "${PS4_REPO}/app20/session/*.cpp" "${PS4_REPO}/app20/session/*.h")
list(FILTER _sess EXCLUDE REGEX "session_stub\\.cpp$")
file(GLOB _app CONFIGURE_DEPENDS "${PS4_REPO}/app20/app/*.cpp" "${PS4_REPO}/app20/app/*.h")
file(GLOB _own CONFIGURE_DEPENDS "${PS4_REPO}/ps4/src/*.c" "${PS4_REPO}/ps4/src/*.cpp" "${PS4_REPO}/ps4/src/*.h"
     "${PS4_REPO}/ps4/include/*.h" "${PS4_REPO}/ps4/cmake/*.cmake" "${PS4_REPO}/ps4/CMakeLists.txt")
set(_all ${PS4_CORE_PATCHES} ${_net} ${_shim} ${_sess} ${_app} ${_own})
list(SORT _all)
set(_manifest "blt2-static-identity-ps4-provisional\ncore=melonDS-ps4@${_head}\npolicy=strict\n")
set(_nfiles 0)
foreach(_abs IN LISTS _all)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_abs}")
  file(RELATIVE_PATH _rel "${PS4_REPO}" "${_abs}")
  file(SHA256 "${_abs}" _fsha)
  string(APPEND _manifest "${_fsha}  ${_rel}\n")
  math(EXPR _nfiles "${_nfiles} + 1")
endforeach()
string(SHA256 PS4_BUILD_IDENTITY "${_manifest}")
set(PS4_BUILD_FILES ${_nfiles})

set(PS4_CORE_HEAD "${_head}")
set(PS4_CORE_VERIFIED "yes (HEAD ${_short} + ${_npatch} patches in order == tree)")
set(PS4_OWN_PATCHES ${_ps4_ps4_patches})
set(PS4_OWN_FILES ${_own})
message(STATUS "[blt2][ps4-id] verified melonDS-ps4@${PS4_CORE_COMMIT_SHORT} (${_npatch} patches in order == tree); "
               "PS4 build identity ${PS4_BUILD_IDENTITY} (strict, files=${PS4_BUILD_FILES}); channel ${PS4_CHANNEL}")
