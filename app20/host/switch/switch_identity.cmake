# app20/host/switch/switch_identity.cmake — Switch core verification and
# static identity header generator modelled on switch20/cmake/switch20_identity.cmake
# and wp2/cmake/blt2_identity.cmake.
#
# Expected inputs before include():
#   BLT2_SW_REPO_ROOT   — path to repository root
#   BLT2_SW_CORE_DIR    — path to switch20/melonDS-sw
#   BLT2_SW_ID_GEN_DIR  — directory where blt2_static_identity.h will be written
#   BLT2_SW_GL          — ON for BLT2_RENDERER=gl (SW-2D S2 on the Switch, docs/SW2D_S2_SWITCH.md): BLT2_SW_CORE_DIR is
#                         switch20/melonDS-sw-gl, wp2/patches-gl/*.patch (+ switch20/patches-gl/*.patch) join the core
#                         series after switch20/patches, in the guard and in the static part, as on the desktop
#                         (app20/cmake/blt2_app.cmake), and the shared DS presenter (host/desktop/gl_present.*) and the
#                         glad build shim (host/switch/compat/*.h) join the hashed host files. The guest part says
#                         renderer=gl (session/emu_session.cpp, compiled with BLT2_RENDERER_GL=1). OFF: unchanged.
#
# Switch B2 (docs/SWITCH_B2.md, finding F14): the static identity computed below over the Switch's own files is now the
# SWITCH BUILD identity (logged as BLT2_SWITCH_BUILD_IDENTITY). The ROOM identity (BLT2_STATIC_IDENTITY, what the relay
# compares) comes from switch_room_class.cmake: the desktop app's static identity and policy "lockstep" when the Switch
# core series is the pinned room-class member, else this build identity under "strict" (fail closed, as before B2).
# Outputs for CMakeLists.txt: BLT2_SW_ROOM_MEMBER (ON = compile the session with BLT2_ENGINE_POLICY_LOCKSTEP=1).

if(NOT DEFINED BLT2_SW_REPO_ROOT)
    message(FATAL_ERROR "switch_identity.cmake requires BLT2_SW_REPO_ROOT")
endif()
if(NOT DEFINED BLT2_SW_CORE_DIR)
    message(FATAL_ERROR "switch_identity.cmake requires BLT2_SW_CORE_DIR")
endif()
if(NOT DEFINED BLT2_SW_ID_GEN_DIR)
    message(FATAL_ERROR "switch_identity.cmake requires BLT2_SW_ID_GEN_DIR")
endif()

set(BLT2_SW_EXPECTED_CORE_COMMIT "906e9ebb27da8c6a715cd7abab4abfe8a8d29427")

file(GLOB BLT2_SW_WP2_PATCHES CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/wp2/patches/*.patch")
list(SORT BLT2_SW_WP2_PATCHES)

file(GLOB BLT2_SW_SWITCH20_PATCHES CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/switch20/patches/*.patch")
list(SORT BLT2_SW_SWITCH20_PATCHES)

set(BLT2_SW_ALL_CORE_PATCHES
    ${BLT2_SW_WP2_PATCHES}
    ${BLT2_SW_SWITCH20_PATCHES}
)

if(NOT BLT2_SW_WP2_PATCHES OR NOT BLT2_SW_SWITCH20_PATCHES)
    message(FATAL_ERROR "[blt2][switch-id] Core patches missing under wp2/patches or switch20/patches")
endif()

set(_sw_prepare "switch20/tools/prepare_core.sh")
if(BLT2_SW_GL)
    # the order of switch20/tools/prepare_core.sh --gl
    file(GLOB BLT2_SW_GL_PATCHES CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/wp2/patches-gl/*.patch")
    list(SORT BLT2_SW_GL_PATCHES)
    file(GLOB BLT2_SW_SWITCH20_GL_PATCHES CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/switch20/patches-gl/*.patch")
    list(SORT BLT2_SW_SWITCH20_GL_PATCHES)
    if(NOT BLT2_SW_GL_PATCHES)
        message(FATAL_ERROR "[blt2][switch-id] BLT2_RENDERER=gl: no GL core patch under wp2/patches-gl")
    endif()
    list(APPEND BLT2_SW_ALL_CORE_PATCHES ${BLT2_SW_GL_PATCHES} ${BLT2_SW_SWITCH20_GL_PATCHES})
    set(_sw_prepare "switch20/tools/prepare_core.sh --gl")
endif()

if(NOT EXISTS "${BLT2_SW_CORE_DIR}/.git")
    message(FATAL_ERROR
        "[blt2][switch-id] Switch core checkout missing at ${BLT2_SW_CORE_DIR}.\n"
        "Run: ${_sw_prepare}")
endif()

find_package(Git QUIET)
if(NOT GIT_FOUND)
    message(FATAL_ERROR "[blt2][switch-id] git is required to verify the Switch core checkout.")
endif()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${BLT2_SW_CORE_DIR}" rev-parse HEAD
    RESULT_VARIABLE _sw_head_rc
    OUTPUT_VARIABLE _sw_head_sha
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT _sw_head_rc EQUAL 0)
    message(FATAL_ERROR "[blt2][switch-id] git rev-parse HEAD failed in ${BLT2_SW_CORE_DIR}")
endif()

if(NOT _sw_head_sha STREQUAL "${BLT2_SW_EXPECTED_CORE_COMMIT}")
    message(FATAL_ERROR
        "[blt2][switch-id] Switch core HEAD mismatch in ${BLT2_SW_CORE_DIR}:\n"
        "  expected: ${BLT2_SW_EXPECTED_CORE_COMMIT}\n"
        "  actual:   ${_sw_head_sha}")
endif()

foreach(_p IN LISTS BLT2_SW_ALL_CORE_PATCHES)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_p}")
endforeach()

set(_sw_tmp_idx "${CMAKE_BINARY_DIR}/CMakeFiles/blt2_switch_id_verify.index")
file(REMOVE "${_sw_tmp_idx}")

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_sw_tmp_idx}"
            "${GIT_EXECUTABLE}" -C "${BLT2_SW_CORE_DIR}" read-tree HEAD
    RESULT_VARIABLE _sw_rt_rc
    ERROR_VARIABLE _sw_rt_err
)
if(NOT _sw_rt_rc EQUAL 0)
    file(REMOVE "${_sw_tmp_idx}")
    message(FATAL_ERROR "[blt2][switch-id] git read-tree failed: ${_sw_rt_err}")
endif()

foreach(_p IN LISTS BLT2_SW_ALL_CORE_PATCHES)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_sw_tmp_idx}"
                "${GIT_EXECUTABLE}" -C "${BLT2_SW_CORE_DIR}" apply --cached "${_p}"
        RESULT_VARIABLE _sw_ap_rc
        ERROR_VARIABLE _sw_ap_err
    )
    if(NOT _sw_ap_rc EQUAL 0)
        file(REMOVE "${_sw_tmp_idx}")
        message(FATAL_ERROR
            "[blt2][switch-id] Failed to stage expected patch ${_p} onto HEAD:\n${_sw_ap_err}")
    endif()
endforeach()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_INDEX_FILE=${_sw_tmp_idx}"
            "${GIT_EXECUTABLE}" -C "${BLT2_SW_CORE_DIR}" diff --name-only
    RESULT_VARIABLE _sw_wt_rc
    OUTPUT_VARIABLE _sw_wt_diff
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
file(REMOVE "${_sw_tmp_idx}")

if(NOT _sw_wt_rc EQUAL 0)
    message(FATAL_ERROR "[blt2][switch-id] git diff against expected patch state failed")
endif()

if(NOT _sw_wt_diff STREQUAL "")
    message(FATAL_ERROR
        "[blt2][switch-id] ${BLT2_SW_CORE_DIR} working tree differs from "
        "906e9eb + the expected patch series (${_sw_prepare}):\n"
        "${_sw_wt_diff}\n"
        "Remove it and run ${_sw_prepare} to reset the Switch core.")
endif()

execute_process(
    COMMAND "${GIT_EXECUTABLE}" -C "${BLT2_SW_CORE_DIR}" status --porcelain --untracked-files=normal -- src CMakeLists.txt cmake
    OUTPUT_VARIABLE _sw_st
)
string(FIND "${_sw_st}" "?? " _sw_untracked)
if(NOT _sw_untracked EQUAL -1)
    message(FATAL_ERROR
        "[blt2][switch-id] Untracked files present in ${BLT2_SW_CORE_DIR}:\n${_sw_st}")
endif()

# Compute deterministic static identity over Option-R net_src + patches + session + app + switch host files.
file(GLOB _sw_net_files CONFIGURE_DEPENDS
    "${BLT2_SW_REPO_ROOT}/wp2/net_src/*.cpp"
    "${BLT2_SW_REPO_ROOT}/wp2/net_src/*.h"
)
if(BLT2_WM_LAYER STREQUAL "clean")
    # BLT2_WM_LAYER=clean (app20/cmake/blt2_app.cmake): the old layers' files are not inputs, the clean ones are
    list(FILTER _sw_net_files EXCLUDE REGEX "/wm_(hle|ds_hle)\\.(cpp|h)$")
    file(GLOB _sw_net_clean_files CONFIGURE_DEPENDS
        "${BLT2_SW_REPO_ROOT}/wp2/net_src_clean/*.cpp"
        "${BLT2_SW_REPO_ROOT}/wp2/net_src_clean/*.h")
    list(APPEND _sw_net_files ${_sw_net_clean_files})
endif()
list(SORT _sw_net_files)

file(GLOB _sw_shim_files CONFIGURE_DEPENDS
    "${BLT2_SW_REPO_ROOT}/wp2/shim/*.h"
)
list(SORT _sw_shim_files)

file(GLOB _sw_session_files CONFIGURE_DEPENDS
    "${BLT2_SW_REPO_ROOT}/app20/session/*.cpp"
    "${BLT2_SW_REPO_ROOT}/app20/session/*.h"
    "${BLT2_SW_REPO_ROOT}/app20/session/switch/*.cpp"
    "${BLT2_SW_REPO_ROOT}/app20/session/switch/*.h"
)
list(FILTER _sw_session_files EXCLUDE REGEX "session_stub\\.cpp$")
list(SORT _sw_session_files)

file(GLOB _sw_app_files CONFIGURE_DEPENDS
    "${BLT2_SW_REPO_ROOT}/app20/app/*.cpp"
    "${BLT2_SW_REPO_ROOT}/app20/app/*.h"
)
list(SORT _sw_app_files)

file(GLOB _sw_host_files CONFIGURE_DEPENDS
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/*.cpp"
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/*.h"
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/ldn/*.cpp"   # [v3.1 LDN-5] build identity only (logs)
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/ldn/*.c"
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/ldn/*.h"
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/*.cmake"
    "${BLT2_SW_REPO_ROOT}/app20/host/switch/CMakeLists.txt"
    "${BLT2_SW_REPO_ROOT}/app20/cmake/switch.cmake"
    # [v3 lanhost] ruling 69 F4: the in-process LAN server compiled into every NRO (CMakeLists.txt blt2_lansrv); the
    # desktop program's main is not in it. Build identity only (logs): the room class stays the desktop static.
    "${BLT2_SW_REPO_ROOT}/app20/lansrv/src/*.cpp"
    "${BLT2_SW_REPO_ROOT}/app20/lansrv/src/*.h"
)
list(FILTER _sw_host_files EXCLUDE REGEX "/app20/lansrv/src/main_lansrv\\.cpp$")
if(BLT2_SW_GL)
    # SW-2D S2: compiled into the gl NRO only (the shared DS presenter, the dlfcn shim of the core's glad.c)
    file(GLOB _sw_host_gl_files CONFIGURE_DEPENDS
        "${BLT2_SW_REPO_ROOT}/app20/host/desktop/gl_present.cpp"
        "${BLT2_SW_REPO_ROOT}/app20/host/desktop/gl_present.h"
        "${BLT2_SW_REPO_ROOT}/app20/host/switch/compat/*.h"
    )
    list(APPEND _sw_host_files ${_sw_host_gl_files})
endif()
list(SORT _sw_host_files)

set(_sw_id_abs
    ${BLT2_SW_ALL_CORE_PATCHES}
    ${_sw_net_files}
    ${_sw_shim_files}
    ${_sw_session_files}
    ${_sw_app_files}
    ${_sw_host_files}
)

list(LENGTH BLT2_SW_ALL_CORE_PATCHES _sw_patch_count)
set(_sw_manifest "blt2-static-identity-v3-switch20\ncore=melonDS-sw@${_sw_head_sha}\npolicy=strict\n")
set(_sw_file_count 0)
foreach(_abs IN LISTS _sw_id_abs)
    if(NOT EXISTS "${_abs}")
        message(FATAL_ERROR "[blt2][switch-id] Static identity input missing: ${_abs}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_abs}")
    file(RELATIVE_PATH _rel "${BLT2_SW_REPO_ROOT}" "${_abs}")
    file(SHA256 "${_abs}" _f_sha)
    string(APPEND _sw_manifest "${_f_sha}  ${_rel}\n")
    math(EXPR _sw_file_count "${_sw_file_count} + 1")
endforeach()

string(SHA256 BLT2_STATIC_IDENTITY_HEX "${_sw_manifest}")
string(SUBSTRING "${_sw_head_sha}" 0 7 _sw_short_sha)
set(BLT2_CORE_COMMIT_SHORT "${_sw_short_sha}+sw20")
set(_sw_core_verified_str "yes (HEAD ${_sw_short_sha} + ${_sw_patch_count} patches in order == tree)")

# Switch B2: the room identity (desktop static + lockstep when the core series is the pinned class member)
set(BLT2_SWITCH_BUILD_IDENTITY_HEX "${BLT2_STATIC_IDENTITY_HEX}")
set(BLT2_SWITCH_BUILD_FILES ${_sw_file_count})
include("${CMAKE_CURRENT_LIST_DIR}/switch_room_class.cmake")
if(BLT2_SW_ROOM_MEMBER)
    set(_sw_room_static "${BLT2_SW_ROOM_STATIC}")
    set(_sw_room_files ${BLT2_SW_ROOM_FILES})
    set(_sw_room_policy "${BLT2_SW_ROOM_POLICY}")
else()
    set(_sw_room_static "${BLT2_STATIC_IDENTITY_HEX}")
    set(_sw_room_files ${_sw_file_count})
    set(_sw_room_policy "strict")
endif()

file(MAKE_DIRECTORY "${BLT2_SW_ID_GEN_DIR}")
set(_sw_hdr "${BLT2_SW_ID_GEN_DIR}/blt2_static_identity.h")
# G06 fix F6: written to a temporary file and copied only when the content changed, so a re-configure of an unchanged
# tree recompiles nothing and links the same NRO (the header's mtime used to change on every configure)
file(WRITE "${_sw_hdr}.tmp"
"// Auto-generated by app20/host/switch/switch_identity.cmake — do not edit.\n"
"#pragma once\n"
"#define BLT2_STATIC_IDENTITY \"${_sw_room_static}\"\n"
"#define BLT2_STATIC_IDENTITY_FILES ${_sw_room_files}\n"
"#define BLT2_IDENTITY_SCOPE \"R\"\n"
"#define BLT2_ENGINE_POLICY_NAME \"${_sw_room_policy}\"\n"
"#define BLT2_CORE_NAME \"melonDS-sw\"\n"
"#define BLT2_CORE_COMMIT \"${BLT2_CORE_COMMIT_SHORT}\"\n"
"#define BLT2_CORE_VERIFIED \"${_sw_core_verified_str}\"\n"
"// Switch B2: the Switch's own file set (host/switch, session/switch, switch20 patches ...), for the logs only\n"
"#define BLT2_SWITCH_BUILD_IDENTITY \"${BLT2_SWITCH_BUILD_IDENTITY_HEX}\"\n"
"#define BLT2_SWITCH_BUILD_FILES ${BLT2_SWITCH_BUILD_FILES}\n"
"#define BLT2_SWITCH_ROOM_CLASS \"${BLT2_SW_ROOM_NOTE}\"\n"
)
configure_file("${_sw_hdr}.tmp" "${_sw_hdr}" COPYONLY)

# [v3.1 CILA2-SW] B1-F4: the message names the core tree that was verified (melonDS-sw-gl for BLT2_SW_GL); the header's
# BLT2_CORE_NAME above stays "melonDS-sw" (unchanged defines)
if(BLT2_SW_GL)
    set(_sw_core_label "melonDS-sw-gl")
else()
    set(_sw_core_label "melonDS-sw")
endif()
message(STATUS
    "[blt2][switch-id] verified ${_sw_core_label}@${BLT2_CORE_COMMIT_SHORT} "
    "build=${BLT2_STATIC_IDENTITY_HEX} (files=${_sw_file_count}); room static=${_sw_room_static} "
    "(files=${_sw_room_files}, policy ${_sw_room_policy}): ${BLT2_SW_ROOM_NOTE}")
