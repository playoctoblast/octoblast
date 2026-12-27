# app20/host/switch/switch_room_class.cmake -- the ROOM identity of the Switch app (Switch B2, finding F14; docs/SWITCH_B2.md).
#
# Problem (G06 F14): the Switch NRO hashed its own file set under policy "strict" (switch_identity.cmake), so its room
# identity never equalled a desktop station's and the relay refused it in every desktop room (REJECT 4).
#
# Rule (B2): a Switch build whose emulation is a proven member of the desktop's lockstep class presents the DESKTOP room
# identity. Concretely, when every condition below holds, the NRO's generated header carries
#   BLT2_STATIC_IDENTITY     = the static identity the desktop app computes (app20/cmake/blt2_app.cmake, option R,
#                              soft renderer), recomputed here over the same files with the same frozen script
#                              (wp2/cmake/blt2_identity.cmake, script mode, unchanged);
#   BLT2_ENGINE_POLICY_NAME  = "lockstep" (the desktop default; the session is compiled with BLT2_ENGINE_POLICY_LOCKSTEP=1)
# and the shared session code (session/net_identity.cpp, kLockstepClass) then prints engine=class:lockstep-1 for the
# Switch's A64 JIT with the defaults and FastMemory off (verified at run time against the constructed console, as on
# the desktop). The guest lines (renderer, pins, BIOS and firmware hashes) come from the same session/emu_session.cpp
# make_args. Result: the same 64-hex room identity as the desktop app for the same BIOS class.
#
# Conditions (fail closed: otherwise the Switch keeps its own strict identity, as before B2):
#   1. soft renderer (the gl NRO is a test build, never shipped: PLAN 8.1 ruling 56);
#   2. the Switch core series (wp2/patches/*.patch + switch20/patches/*.patch, applied to 906e9eb in switch20/melonDS-sw
#      and verified by switch_identity.cmake) is byte-identical to the pinned series below. The pin is the evidence
#      key: a changed core patch takes the Switch out of the room class until a new replay re-pins it;
#   3. this file can recompute the desktop file list (all inputs present).
#
# Evidence for the pin (class membership, PLAN 8.1 rulings 31/38; docs/E13_REAL_BIOS.md, docs/G07_BIOS_REPLAY.md):
#   * E10 console session 2 (docs/evidence/e10/console2/README.md): the Switch A64 JIT (fm0) replayed rec8 (FreeBIOS,
#     8 stations, 89,515 ticks) game-tick identical to the desktop class, game=00d8d011a3f6b474. That console run used
#     the series of 20 Oct (906e9eb + 3 patches);
#   * G07 host check (docs/G07_BIOS_REPLAY.md 4): the CURRENT series (906e9eb + wp2 0001-0004 + switch20 0003-0005,
#     pinned below) replayed rec8s with the owner's real BIOS (seg0 2ab8d2edded6bc55, seg1 6d292f17af17b9bc) and the
#     FreeBIOS rec8 control (00d8d011a3f6b474) identical, A64 JIT and interpreter, in the switch20 frontend's arm64
#     host build (macOS: the __SWITCH__ code paths of the patches are not compiled there);
#   * PENDING: the console G07 run (switch20/out_g07, g01-g03) for the current series on the Switch itself. If it
#     differs, delete the pin (the Switch falls back to its strict identity and leaves the desktop rooms).
#   * v3.1 (docs/V31_SW1200.md §5): wp2/patches/0005-soft2d-threaded.patch (the threaded soft 2D renderer, SW-1200)
#     joined the series. It is display-only: the desktop gates compare the FULL emulation state of every frame (main RAM,
#     shared WRAM, ARM7 WRAM, VRAM, palette/OAM, CPU registers, timestamps) of the 3.0 core with the 0005 core at 0, 1 and
#     2 workers on rec8 (JIT and interpreter), story mode with real 3D and the 8-player battle: equal on every frame. The
#     Switch series itself (wp2 0001-0005 + switch20 0003-0005) in the switch20 frontend's arm64 host build replayed the
#     FreeBIOS rec8 control at 0, 1 and 2 workers, A64 JIT and interpreter: game=00d8d011a3f6b474 in all six. The G07
#     real-BIOS rec8s replay could NOT be re-run: its inputs (blt2-2.0-gemini/docs/evidence/e13/rec8s_inputs) are no longer
#     on the owner's Mac; the emulation code it covered is unchanged (0005 touches only GPU.cpp's renderer factory line and
#     the soft 2D renderer files). The console room run of the v3.1 TEST set is the end-to-end check.
#   * 3.5 CORE-35 (docs/v35/CORE-35.md): wp2/patches/0004 (FaultHandler declines a fault when the JIT runs without fast
#     memory: E13-6 / X64-1) and 0005 (the [soft2d-mt] periodic line O(1): SW12-C1; SetSoft2DSkipPictures, the boot
#     fast-forward's pictures skipped: SWBOOT-1 option A) rewritten. Neither touches emulation: core35/boot/skip_gates.sh
#     compared the FULL state of every frame (8-player battle 20,500 frames, story with real 3D 30,000 frames; JIT and
#     interpreter) of the 3.0 core with the CORE-35 core at 0, 1, 2 workers, inline, and with every picture skipped
#     (or the first 2,400): 22 of 22 equal on every frame. The Switch series itself in the switch20 frontend's arm64 host
#     build replayed the FreeBIOS rec8 control at 0, 1, 2 workers and 1 worker with every picture skipped, A64 JIT and
#     interpreter: game=00d8d011a3f6b474 (ticks 89,515, ts as before) in all eight.
#
# Inputs (set before include): BLT2_SW_REPO_ROOT, BLT2_SW_GL. Outputs:
#   BLT2_SW_ROOM_MEMBER      ON/OFF
#   BLT2_SW_ROOM_STATIC      64 hex (only when ON)
#   BLT2_SW_ROOM_FILES       number of hashed files (only when ON)
#   BLT2_SW_ROOM_POLICY      "lockstep" (only when ON)
#   BLT2_SW_ROOM_NOTE        one line for the log / header (member + evidence, or the reason it is not one)
#   BLT2_SW_ROOM_FILE_LIST   the desktop-rule file list, relative to the repo root (for the B2 equality check)

# [REPLAY-SIMID] the simulation static header (session/sim_identity.cpp) exists only for a room-class member (below): a
# Switch outside the class keeps the room-identity rule for its recordings (its own strict class differs anyway)
if(DEFINED BLT2_SW_ID_GEN_DIR)
  file(REMOVE "${BLT2_SW_ID_GEN_DIR}/blt2_sim_identity.h")
endif()
set(BLT2_SW_ROOM_MEMBER OFF)
set(BLT2_SW_ROOM_STATIC "")
set(BLT2_SW_ROOM_FILES 0)
set(BLT2_SW_ROOM_POLICY "")
set(BLT2_SW_ROOM_NOTE "")
set(BLT2_SW_ROOM_FILE_LIST "")

# ── the pin: the Switch core series the class evidence covers (sha256, path relative to the repo root) ──
set(BLT2_SW_ROOM_PINNED_SERIES
    "5b8b5eddfbf38c65da2e39fe28a294d0001307c6ccf1b761076907035a875f43  wp2/patches/0001-blt2-e6-layerA-seams-H1-runslice.patch"
    "3062ecedd341f45db4f7de59d68f48a97dbd1fc42436b72be2a8df87c145ca4a  wp2/patches/0002-macos-x86_64-jit-mmap.patch"
    "b46ea427491bd37520491d3192a7b36363306e4b2fd18f6674cbcbd0c3f2d69d  wp2/patches/0003-x64-jit-near-skips.patch"
    "ca529af8e7b18f56e2617af03c64d0b9166a0ee217c5bcd32d4803463a3a24a8  wp2/patches/0004-jit-fault-handler-chain.patch"
    "7d03c778ee2fad83489425d23ce82d7f914a00c203d0510848dc6bc652175b74  wp2/patches/0005-soft2d-threaded.patch"
    "76fd7dc8c521e40359f0401f188a20621e1691c5e813eacab62fcb09ce6ade7e  wp2/patches/0006-spu-music-effects-gain.patch"
    "84123eb395dda50df776d946b1339837c730655a63352f467c532f13ad63aa19  wp2/patches/0007-guest-bounds.patch"
    "f9fffcc03cd6f2559c81a2d1af643e93952c3d8e89d3ad74a96ec1a46f99016f  switch20/patches/0003-switch20-e10-core.patch"
    "a5d018fa06dd610423a50a1726418a0afac392000041b2d1331cefbea48ce6d9  switch20/patches/0004-switch20-perf-fastmem.patch"
    "fe5a855601d143a17df59a440361851ef9b38aaeb4be575fe2c22de0356040a2  switch20/patches/0005-switch20-perf3-jit-counters.patch")
set(BLT2_SW_ROOM_EVIDENCE
    "E10 console2 rec8 FreeBIOS SAME (series of 20 Oct); G07 host check rec8s real BIOS + rec8 SAME (3.0 series); v3.1 0005: desktop full-state frame gates 0/1/2 workers SAME + Switch-series host rec8 FreeBIOS 0/1/2 workers SAME (rec8s inputs gone); console G07 pending; 3.5 CORE-35 (0004 fault path, 0005 log + boot picture skip): desktop full-state frame gates 0/1/2 workers + skip SAME, Switch-series host rec8 FreeBIOS 0/1/2 workers + skip SAME; 3.5 SES-AYRI-1 0006 (host-side music / effects gains, emulated memory read only, savestate unchanged): desktop full-state frame gates battle 9000 + story 30000 frames, JIT and interpreter, gains 100/0, 0/100, forced split SAME as the series without 0006; replay of this series on the device pending; 3.7 X-GUVENLIK 0007 (bounds of what a guest program reaches): desktop full-state frame gates battle 9000 + story 30000 frames (27228 with 3D), JIT and interpreter, every frame SAME as the series without 0007, three real 3.6 recordings with equal digests (docs/v37/X-GUVENLIK.md); replay of this series on the device pending; 3.7 V-ADRES 0006: one comment line reworded (source of the table layout), every code line byte-identical (docs/v37/V-ADRES.md)")

function(_blt2_sw_room_series out)
  file(GLOB _wp2 RELATIVE "${BLT2_SW_REPO_ROOT}" CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/wp2/patches/*.patch")
  file(GLOB _sw RELATIVE "${BLT2_SW_REPO_ROOT}" CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/switch20/patches/*.patch")
  list(SORT _wp2)
  list(SORT _sw)
  set(_l "")
  foreach(p IN LISTS _wp2 _sw)
    file(SHA256 "${BLT2_SW_REPO_ROOT}/${p}" _h)
    list(APPEND _l "${_h}  ${p}")
  endforeach()
  set(${out} "${_l}" PARENT_SCOPE)
endfunction()

# The desktop app's static identity inputs, option R, soft renderer: a copy of the rules in app20/cmake/blt2_app.cmake
# ("network identity v3 of the app"). That file and app20/CMakeLists.txt are themselves identity inputs of the desktop,
# so they are not edited to share this list; tools/check_room_identity.sh compares the result with the desktop build's
# own identity_files.txt and --print-identity, so a drift of the rules fails that check.
function(_blt2_sw_desktop_files out)
  set(_root "${BLT2_SW_REPO_ROOT}")
  set(_txt_ext "\\.(cpp|h|hpp|c|mm|cmake|inl)$|/CMakeLists\\.txt$")
  set(_id_app "")
  foreach(d app20/session app20/host app20/app)
    file(GLOB_RECURSE _f RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/${d}/*")
    list(FILTER _f INCLUDE REGEX "${_txt_ext}")
    list(FILTER _f EXCLUDE REGEX "session_stub\\.cpp$")
    list(FILTER _f EXCLUDE REGEX "^app20/(host|session)/switch/")
    list(APPEND _id_app ${_f})
  endforeach()
  if(NOT EXISTS "${_root}/app20/host/desktop/main_desktop.cpp")
    list(APPEND _id_app app20/tests/session_host/main_cli_only.cpp)
  endif()
  file(GLOB _id_net RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/wp2/net_src/*.cpp" "${_root}/wp2/net_src/*.h")
  if(BLT2_WM_LAYER STREQUAL "clean")   # the clean rule of app20/cmake/blt2_app.cmake (BLT2_WM_LAYER)
    list(FILTER _id_net EXCLUDE REGEX "/wm_(hle|ds_hle)\\.(cpp|h)$")
    file(GLOB _id_net_clean RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/wp2/net_src_clean/*.cpp"
         "${_root}/wp2/net_src_clean/*.h")
    list(APPEND _id_net ${_id_net_clean})
  endif()
  file(GLOB _id_shim RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/wp2/shim/*.h")
  file(GLOB _id_patches RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/wp2/patches/*.patch")
  list(SORT _id_app)
  list(SORT _id_net)
  list(SORT _id_shim)
  list(SORT _id_patches)
  set(_id_rel ${_id_app} ${_id_net} ${_id_shim} ${_id_patches}
      app20/CMakeLists.txt app20/cmake/blt2_app.cmake app20/cmake/blt2_identity_scope.cmake wp2/cmake/blt2_identity.cmake)
  list(REMOVE_DUPLICATES _id_rel)
  set(${out} "${_id_rel}" PARENT_SCOPE)
  set(_blt2_sw_desktop_patches "${_id_patches}" PARENT_SCOPE)
endfunction()

# the one switch: OFF gives the pre-B2 strict identity (a negative control for the gates; or the main session's quick way
# out if the console G07 run differs, until the pin is deleted)
option(BLT2_SW_ROOM_CLASS "Switch B2: present the desktop room identity when the core series is the pinned member" ON)
if(NOT BLT2_SW_ROOM_CLASS)
  set(BLT2_SW_ROOM_NOTE "not a room-class member: switched off (-DBLT2_SW_ROOM_CLASS=OFF); own strict identity")
  message(STATUS "[blt2][switch-id] ${BLT2_SW_ROOM_NOTE}")
  return()
endif()

if(BLT2_SW_GL)
  set(BLT2_SW_ROOM_NOTE "not a room-class member: gl renderer (test build, PLAN 8.1 ruling 56); own strict identity")
  return()
endif()

_blt2_sw_room_series(_series)
if(NOT "${_series}" STREQUAL "${BLT2_SW_ROOM_PINNED_SERIES}")
  string(REPLACE ";" "\n  " _got "${_series}")
  message(WARNING
    "[blt2][switch-id] the Switch core series differs from the room-class pin (switch_room_class.cmake):\n  ${_got}\n"
    "The NRO keeps its own strict identity and cannot join desktop rooms until a replay re-pins the series.")
  set(BLT2_SW_ROOM_NOTE "not a room-class member: core series differs from the pin; own strict identity")
  return()
endif()

_blt2_sw_desktop_files(_files)
foreach(f IN LISTS _files)
  if(NOT EXISTS "${BLT2_SW_REPO_ROOT}/${f}")
    set(BLT2_SW_ROOM_NOTE "not a room-class member: desktop identity input ${f} missing; own strict identity")
    message(WARNING "[blt2][switch-id] ${BLT2_SW_ROOM_NOTE}")
    return()
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/${f}")
endforeach()
list(LENGTH _files _n)
list(JOIN _files "|" _files_arg)
list(JOIN _blt2_sw_desktop_patches "|" _patches_arg)
set(_room_dir "${CMAKE_BINARY_DIR}/room_identity")
file(MAKE_DIRECTORY "${_room_dir}")
# The frozen desktop script in script mode, with no CORE_DIR: its core guard is skipped (switch_identity.cmake verified
# the Switch core above); the hash does not depend on the guard. Its "not verified" warning is captured, not shown.
execute_process(
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${BLT2_SW_REPO_ROOT}" "-DFILES=${_files_arg}" -DCORE_NAME=melonDS
          -DCORE_COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427 "-DCORE_PATCHES=${_patches_arg}" -DENGINE_POLICY=lockstep
          "-DOUT=${_room_dir}/desktop_static_identity.h" -P "${BLT2_SW_REPO_ROOT}/wp2/cmake/blt2_identity.cmake"
  RESULT_VARIABLE _rc
  OUTPUT_VARIABLE _out
  ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0 OR NOT EXISTS "${_room_dir}/desktop_static_identity.h")
  message(FATAL_ERROR "[blt2][switch-id] the desktop identity script failed (rc ${_rc}):\n${_out}\n${_err}")
endif()
file(STRINGS "${_room_dir}/desktop_static_identity.h" _line REGEX "^#define BLT2_STATIC_IDENTITY \"[0-9a-f]+\"$")
string(REGEX REPLACE "^#define BLT2_STATIC_IDENTITY \"([0-9a-f]+)\"$" "\\1" _static "${_line}")
string(LENGTH "${_static}" _sl)
if(NOT _sl EQUAL 64)
  message(FATAL_ERROR "[blt2][switch-id] could not read the desktop static identity from ${_room_dir}/desktop_static_identity.h")
endif()
string(REPLACE ";" "\n" _list_txt "${_files}")
file(WRITE "${_room_dir}/identity_files.txt"
     "# app20 static identity inputs (option R), relative to blt2-2.0/ -- Switch B2 room class (desktop rules)\n${_list_txt}\n")

# [REPLAY-SIMID] the simulation static with the desktop rules (app20/cmake/blt2_sim_identity.cmake, soft renderer, policy
# lockstep): the same value as the desktop build's, so a recording plays across platforms of the same simulation
include("${BLT2_SW_REPO_ROOT}/app20/cmake/blt2_sim_identity.cmake")
blt2_sim_identity_files("${BLT2_SW_REPO_ROOT}" OFF _sim_files)
foreach(f IN LISTS _sim_files)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BLT2_SW_REPO_ROOT}/${f}")
endforeach()
list(JOIN _sim_files "|" _sim_arg)
if(DEFINED BLT2_SW_ID_GEN_DIR)
  file(MAKE_DIRECTORY "${BLT2_SW_ID_GEN_DIR}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" "-DROOT=${BLT2_SW_REPO_ROOT}" "-DFILES=${_sim_arg}"
            -DCORE_COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427 -DENGINE_POLICY=lockstep
            "-DOUT=${BLT2_SW_ID_GEN_DIR}/blt2_sim_identity.h" -P "${BLT2_SW_REPO_ROOT}/app20/cmake/blt2_sim_identity.cmake"
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "[blt2][switch-id] the simulation identity script failed (rc ${_rc}):\n${_out}\n${_err}")
  endif()
endif()

set(BLT2_SW_ROOM_MEMBER ON)
set(BLT2_SW_ROOM_STATIC "${_static}")
set(BLT2_SW_ROOM_FILES ${_n})
set(BLT2_SW_ROOM_POLICY "lockstep")
set(BLT2_SW_ROOM_FILE_LIST "${_files}")
set(BLT2_SW_ROOM_NOTE "room-class member (desktop static, policy lockstep): ${BLT2_SW_ROOM_EVIDENCE}")
message(STATUS "[blt2][switch-id] room identity = desktop static ${_static} (${_n} files, policy lockstep)")
