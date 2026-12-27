# ps4/cmake/ps4_room_class.cmake -- PS4-7: the ROOM identity of the PS4 app (the Switch B2 rule, finding F14; docs/v35/PS4-7.md).
#
# The same rule as app20/host/switch/switch_room_class.cmake, applied to the PS4 core series: a PS4 build whose emulation is a
# proven member of the desktop's lockstep class presents the DESKTOP room identity. When every condition below holds, the
# generated blt2_static_identity.h (ps4_identity.cmake) carries
#   BLT2_STATIC_IDENTITY     = the static identity the desktop app computes (app20/cmake/blt2_app.cmake, option R, soft
#                              renderer), recomputed here over the same files with the same frozen script
#                              (wp2/cmake/blt2_identity.cmake, script mode, unchanged);
#   BLT2_ENGINE_POLICY_NAME  = "lockstep" (ps4_app.cmake then compiles the session with BLT2_ENGINE_POLICY_LOCKSTEP=1)
# and the shared session code (session/net_identity.cpp, kLockstepClass) prints engine=class:lockstep-1 for the PS4's x64 JIT
# with the defaults and FastMemory off (ps4/patches/0006: IsFastMemSupported() is false on __ORBIS__), i.e. the row
# {JitX64, {32, true, true, false}} (the 2015 Air row, phase 5a ruling 33), verified at run time against the constructed
# console as on the desktop. The guest lines (renderer, pins, BIOS and firmware hashes) come from the same
# session/emu_session.cpp make_args. Result: the same 64-hex room identity as the desktop app for the same BIOS class.
#
# Conditions (fail closed: otherwise the PS4 keeps its own strict build identity, as before PS4-7):
#   1. PS4_ROOM_CLASS is ON (default);
#   2. the PS4 core series (wp2/patches/*.patch + ps4/patches/*.patch in name order, applied to 906e9eb in ps4/melonDS-ps4 and
#      verified by ps4_core_guard.cmake) is byte-identical to the pinned series below. The pin is the evidence key: ANY change
#      of a core patch (a CORE-35-style rewrite of wp2 0004/0005, a new wp2 or ps4 patch, one byte of ps4 0006-0011) takes the
#      PS4 out of the room class until a new rec8 replay re-pins the series. Nothing has to remember to drop it;
#   3. this file can recompute the desktop file list (all inputs present);
#   4. (CLEAN-TAK-1) either WM layers: the desktop file list below follows BLT2_WM_LAYER exactly as app20/cmake/blt2_app.cmake
#      does (clean: the derived files out, wp2/net_src_clean in), so a clean PS4 build carries the clean desktop static.
#
# Evidence for the pin (class membership, PLAN 8.1 rulings 24, 31, 33, 133; docs/v35/PS4-7.md section 3):
#   * console, 10 Nov 2026 (docs/v31/w1_PS4JIT.md, evidence docs/evidence/ps4_jit_20261109/jit-thinlto-r1full/): the PS4 x64 JIT
#     (fastmem off, ThinLTO, 2 soft-2D workers) replayed the WHOLE rec8 (FreeBIOS, 8 stations, 89,515 ticks): 15/15 checkpoints
#     and game=00d8d011a3f6b474 SAME, every field incl. ts (2920cda2637feabe) equal to the Air x64 JIT fm0 and Windows x64 JIT
#     columns. Series of that run: wp2 0001-0005 of 3.1 + ps4 0006-0011 (these exact ps4 bytes);
#   * 3.5 CORE-35 (docs/v35/CORE-35.md section 4): wp2 0004 (fault handler declines a fault when the JIT runs without fast
#     memory) and 0005 (soft-2D periodic line, picture skip) rewritten; the desktop full-state frame gates compared the FULL
#     emulation state of every frame of the 3.0 core and the CORE-35 core, JIT and interpreter, 0/1/2 workers, skip: 22/22
#     equal on every frame;
#   * 3.5 PS4-7 (this job, this Mac): the CURRENT PS4 series built for arm64 (ps4/patches 0006/0007 compile only for __ORBIS__,
#     0008-0011 only under their opt-in macros, so the host build runs the shared core code of the series) replayed the whole
#     FreeBIOS rec8 in ps4bench (r1: 15/15 checkpoints, game=00d8d011a3f6b474, every field against the published row of its
#     engine), A64 JIT (fastmem off) and interpreter;
#   * PENDING (console step of docs/v35/PS4-7.md): the whole rec8 on the console for THIS series (ps4bench JIT ThinLTO r1). If
#     it differs, delete the pin (PS4_ROOM_CLASS=OFF is the quick way out until then). The real-BIOS part is job G07-35.
#
# Inputs (set before include): PS4_REPO. Outputs:
#   PS4_ROOM_MEMBER      ON/OFF
#   PS4_ROOM_STATIC      64 hex (only when ON)
#   PS4_ROOM_FILES       number of hashed files (only when ON)
#   PS4_ROOM_POLICY      "lockstep" (only when ON)
#   PS4_ROOM_NOTE        one line for the log / header (member + evidence, or the reason it is not one)
#   PS4_ROOM_FILE_LIST   the desktop-rule file list, relative to the repo root (written to <build>/room_identity/identity_files.txt)
#   PS4_ROOM_SIM_FILES   the simulation-static file list with the desktop rules (only when ON; ps4_identity.cmake hashes it)
set(PS4_ROOM_MEMBER OFF)
set(PS4_ROOM_STATIC "")
set(PS4_ROOM_FILES 0)
set(PS4_ROOM_POLICY "")
set(PS4_ROOM_NOTE "")
set(PS4_ROOM_FILE_LIST "")
set(PS4_ROOM_SIM_FILES "")

# ── the pin: the PS4 core series the class evidence covers (sha256, path relative to the repo root) ──
# wp2 0001-0005 = the CORE-35 series (the same lines as the Switch pin, switch_room_class.cmake); ps4 0006-0011 = the friend's
# JIT patch as received (docs/v31/w1_PS4JIT.md, patch sha256 377e22fe...).
set(PS4_ROOM_PINNED_SERIES
    "5b8b5eddfbf38c65da2e39fe28a294d0001307c6ccf1b761076907035a875f43  wp2/patches/0001-blt2-e6-layerA-seams-H1-runslice.patch"
    "3062ecedd341f45db4f7de59d68f48a97dbd1fc42436b72be2a8df87c145ca4a  wp2/patches/0002-macos-x86_64-jit-mmap.patch"
    "b46ea427491bd37520491d3192a7b36363306e4b2fd18f6674cbcbd0c3f2d69d  wp2/patches/0003-x64-jit-near-skips.patch"
    "ca529af8e7b18f56e2617af03c64d0b9166a0ee217c5bcd32d4803463a3a24a8  wp2/patches/0004-jit-fault-handler-chain.patch"
    "7d03c778ee2fad83489425d23ce82d7f914a00c203d0510848dc6bc652175b74  wp2/patches/0005-soft2d-threaded.patch"
    "76fd7dc8c521e40359f0401f188a20621e1691c5e813eacab62fcb09ce6ade7e  wp2/patches/0006-spu-music-effects-gain.patch"
    "84123eb395dda50df776d946b1339837c730655a63352f467c532f13ad63aa19  wp2/patches/0007-guest-bounds.patch"
    "7fa8bb19379391ad23ce6c8380a395d25d7a4ab31eecf3e48d9584bb0f55da29  ps4/patches/0006-ps4-jit-rwx.patch"
    "abf2a09c2610616dd8f953edaa01cf95f2fb2654dc41abf240f85d0e21a73bea  ps4/patches/0007-ps4-jit-constant-tls.patch"
    "7ae7c0ac1e2c6b85377fabeb8155a6b7d2cd2ab1635e38070df68e8303715502  ps4/patches/0008-ps4-rec8-profile.patch"
    "8c747dc6a266b80a2fb81f688b5ea1613aca1e3e92c71467a75fd1e7e6a9bfab  ps4/patches/0009-ps4-rec8-profile-inline-2d.patch"
    "3babe994c12adaa862f5df7a43a6dadb2883725cd3a56ab69034b52b4e8a0831  ps4/patches/0010-ps4-rec8-profile-slice.patch"
    "3d7d453d17920d010649d965a165b55e18d07b99477ff764fb683f4a288cfe33  ps4/patches/0011-ps4-rec8-inline-jit-lookup.patch")
set(PS4_ROOM_EVIDENCE
    "console 10 Nov rec8 x64 JIT fm0 full 15/15 + every field SAME (3.1 wp2 series + these ps4 patches); 3.5 CORE-35 desktop full-state frame gates 22/22 SAME (wp2 0004/0005); PS4-7 host rec8 of THIS series 15/15 + full digest SAME (A64 JIT fm0, interpreter); console rec8 of this series pending; real BIOS: G07-35; 3.5 SES-AYRI-1 0006 (host-side music / effects gains, emulated memory read only, savestate unchanged): desktop full-state frame gates battle 9000 + story 30000 frames, JIT and interpreter, gains 100/0, 0/100, forced split SAME as the series without 0006; replay of this series on the device pending; 3.7 X-GUVENLIK 0007 (bounds of what a guest program reaches): desktop full-state frame gates battle 9000 + story 30000 frames (27228 with 3D), JIT and interpreter, every frame SAME as the series without 0007, three real 3.6 recordings with equal digests (docs/v37/X-GUVENLIK.md); replay of this series on the device pending; 3.7 V-ADRES 0006: one comment line reworded (source of the table layout), every code line byte-identical (docs/v37/V-ADRES.md)")

function(_ps4_room_series out)
  file(GLOB _wp2 RELATIVE "${PS4_REPO}" CONFIGURE_DEPENDS "${PS4_REPO}/wp2/patches/*.patch")
  file(GLOB _ps4 RELATIVE "${PS4_REPO}" CONFIGURE_DEPENDS "${PS4_REPO}/ps4/patches/*.patch")
  list(SORT _wp2)
  list(SORT _ps4)
  set(_l "")
  foreach(p IN LISTS _wp2 _ps4)
    file(SHA256 "${PS4_REPO}/${p}" _h)
    list(APPEND _l "${_h}  ${p}")
  endforeach()
  set(${out} "${_l}" PARENT_SCOPE)
endfunction()

# The desktop app's static identity inputs, option R, soft renderer, old WM layers: the same copy of the rules in
# app20/cmake/blt2_app.cmake ("network identity v3 of the app") that switch_room_class.cmake keeps (_blt2_sw_desktop_files).
# Those files are identity inputs (desktop or Switch build), so they are not edited to share the list;
# app20/host/switch/tools/check_room_identity.sh --ps4-build compares this list with the desktop build's own
# identity_files.txt and the static with its --print-identity, so a drift of the rules fails that check.
function(_ps4_room_desktop_files out patches_out)
  set(_root "${PS4_REPO}")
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
  if(BLT2_WM_LAYER STREQUAL "clean")   # [CLEAN-TAK-1] the clean rule of app20/cmake/blt2_app.cmake
    list(FILTER _id_net EXCLUDE REGEX "/wm_(hle|ds_hle)\\.(cpp|h)$")
    file(GLOB _id_net_clean RELATIVE "${_root}" CONFIGURE_DEPENDS "${_root}/wp2/net_src_clean/*.cpp" "${_root}/wp2/net_src_clean/*.h")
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
  set(${patches_out} "${_id_patches}" PARENT_SCOPE)
endfunction()

# the one switch: OFF gives the pre-PS4-7 strict identity (a negative control for the gates, or the main session's quick way
# out if the console rec8 of this series differs, until the pin is deleted)
option(PS4_ROOM_CLASS "PS4-7: present the desktop room identity when the PS4 core series is the pinned member" ON)
if(NOT PS4_ROOM_CLASS)
  set(PS4_ROOM_NOTE "not a room-class member: switched off (-DPS4_ROOM_CLASS=OFF); own strict identity")
  message(STATUS "[blt2][ps4-id] ${PS4_ROOM_NOTE}")
  return()
endif()
if(DEFINED BLT2_WM_LAYER AND NOT BLT2_WM_LAYER MATCHES "^(old|clean)$")
  set(PS4_ROOM_NOTE "not a room-class member: unknown WM layers ${BLT2_WM_LAYER}; own strict identity")
  message(WARNING "[blt2][ps4-id] ${PS4_ROOM_NOTE}")
  return()
endif()

_ps4_room_series(_series)
if(NOT "${_series}" STREQUAL "${PS4_ROOM_PINNED_SERIES}")
  string(REPLACE ";" "\n  " _got "${_series}")
  message(WARNING
    "[blt2][ps4-id] the PS4 core series differs from the room-class pin (ps4/cmake/ps4_room_class.cmake):\n  ${_got}\n"
    "The eboot keeps its own strict identity and cannot join desktop rooms until a rec8 replay re-pins the series.")
  set(PS4_ROOM_NOTE "not a room-class member: core series differs from the pin; own strict identity")
  return()
endif()

_ps4_room_desktop_files(_files _patches)
foreach(f IN LISTS _files)
  if(NOT EXISTS "${PS4_REPO}/${f}")
    set(PS4_ROOM_NOTE "not a room-class member: desktop identity input ${f} missing; own strict identity")
    message(WARNING "[blt2][ps4-id] ${PS4_ROOM_NOTE}")
    return()
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS4_REPO}/${f}")
endforeach()
list(LENGTH _files _n)
list(JOIN _files "|" _files_arg)
list(JOIN _patches "|" _patches_arg)
set(_room_dir "${CMAKE_BINARY_DIR}/room_identity")
file(MAKE_DIRECTORY "${_room_dir}")
# The frozen desktop script in script mode, with no CORE_DIR: its core guard is skipped (ps4_core_guard.cmake verified the PS4
# core); the hash does not depend on the guard. Its "not verified" warning is captured, not shown.
execute_process(
  COMMAND "${CMAKE_COMMAND}" "-DROOT=${PS4_REPO}" "-DFILES=${_files_arg}" -DCORE_NAME=melonDS
          -DCORE_COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427 "-DCORE_PATCHES=${_patches_arg}" -DENGINE_POLICY=lockstep
          "-DOUT=${_room_dir}/desktop_static_identity.h" -P "${PS4_REPO}/wp2/cmake/blt2_identity.cmake"
  RESULT_VARIABLE _rc
  OUTPUT_VARIABLE _out
  ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0 OR NOT EXISTS "${_room_dir}/desktop_static_identity.h")
  message(FATAL_ERROR "[blt2][ps4-id] the desktop identity script failed (rc ${_rc}):\n${_out}\n${_err}")
endif()
file(STRINGS "${_room_dir}/desktop_static_identity.h" _line REGEX "^#define BLT2_STATIC_IDENTITY \"[0-9a-f]+\"$")
string(REGEX REPLACE "^#define BLT2_STATIC_IDENTITY \"([0-9a-f]+)\"$" "\\1" _static "${_line}")
string(LENGTH "${_static}" _sl)
if(NOT _sl EQUAL 64)
  message(FATAL_ERROR "[blt2][ps4-id] could not read the desktop static identity from ${_room_dir}/desktop_static_identity.h")
endif()
string(REPLACE ";" "\n" _list_txt "${_files}")
file(WRITE "${_room_dir}/identity_files.txt"
     "# app20 static identity inputs (option R), relative to blt2-2.0/ -- PS4-7 room class (desktop rules)\n${_list_txt}\n")

# [REPLAY-SIMID] the simulation static with the desktop rules (app20/cmake/blt2_sim_identity.cmake, soft renderer, policy
# lockstep), as the Switch's room class: the same value as the desktop build's, so a recording plays across platforms
include("${PS4_REPO}/app20/cmake/blt2_sim_identity.cmake")
blt2_sim_identity_files("${PS4_REPO}" OFF _sim_files)
foreach(f IN LISTS _sim_files)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS4_REPO}/${f}")
endforeach()

set(PS4_ROOM_MEMBER ON)
set(PS4_ROOM_STATIC "${_static}")
set(PS4_ROOM_FILES ${_n})
set(PS4_ROOM_POLICY "lockstep")
set(PS4_ROOM_FILE_LIST "${_files}")
set(PS4_ROOM_SIM_FILES "${_sim_files}")
set(PS4_ROOM_NOTE "room-class member (desktop static, policy lockstep): ${PS4_ROOM_EVIDENCE}")
message(STATUS "[blt2][ps4-id] room identity = desktop static ${_static} (${_n} files, policy lockstep)")
