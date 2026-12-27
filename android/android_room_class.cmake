# android/android_room_class.cmake -- the ROOM identity of the Android app (3.5 AND-ID; docs/v35/AND-ID.md), after the Switch
# B2 rule (app20/host/switch/switch_room_class.cmake) and the PS4 one (ps4/cmake/ps4_room_class.cmake).
#
# The Android native build (android/CMakeLists.txt) is app20's own real app: app20/cmake/blt2_app.cmake hashes the SAME
# option-R file list as the desktop, so the static identity it computes equals the desktop's whenever the engine policy is
# the same. Before AND-ID that was unconditional. This file makes it a decision with evidence behind it (rulings 31, 33,
# 38, 133): the Android build presents the DESKTOP room identity (policy "lockstep": the static of the desktop build of the
# same commit, and at run time engine=class:lockstep-1 from session/net_identity.cpp kLockstepClass row
# {JitA64, {32, true, true, false}}) ONLY when all three conditions below hold. Otherwise it is configured with policy
# "strict": its static and its simulation static are then another number than every shipped build's, and the engine line
# is a strict token, so every desktop/Switch/PS4 room refuses it with REJECT 4 (BUILD_MISMATCH) and its recordings are
# "Uyumsuz sürüm" elsewhere (fail closed).
#
# Why the static must carry it and the run-time class check alone is not enough: an app room on a JIT that is NOT a class
# member falls back to the interpreter (session/emu_session.cpp, "app room: this JIT is not a lockstep-class member ->
# interpreter"), and the interpreter IS a class member. A fastmem-on (fm1) APK built with policy lockstep would therefore
# still enter desktop rooms (on the interpreter, far too slow on a phone). With this file an fm1 build is not a member, its
# policy is strict, and the room refuses it.
#
# Conditions (all must hold; fail closed):
#   1. software rendering: BLT2_RENDERER = soft (the GL core tree melonDS-2.0-gl is another core; ruling 56);
#   2. the core series is the desktop's and is the pinned one: the core tree is <repo>/melonDS-2.0 (the desktop tree,
#      906e9eb + wp2/patches/*.patch, verified at build time by the desktop core guard in blt2_app.cmake), there is no
#      Android-only core patch (android/patches/ must not exist), and the series wp2/patches/*.patch is byte-identical to
#      OCTO_ROOM_PINNED_SERIES below. The pin is the EVIDENCE key, not the room number: a changed or added core patch takes
#      Android out of the class until the device replays (section "Re-pin") are run again for the new series;
#   3. A64 JIT with fastmem off (fm0): arm64-v8a, the core's JIT not switched off (ENABLE_JIT), and no fastmem test macro
#      (OCTO_ANDROID_FASTMEM_TEST, or BLT2_ANDROID_FASTMEM_TEST in the compiler flags: session/emu_session.cpp then lets the
#      JIT run with fastmem on, the "fm1" engine).
# The room NUMBER is not pinned: it is recomputed at every configure from the current desktop inputs, so desktop-only
# changes (the 3.5 identity batch, the clean layer switch) reach Android by themselves; check_room_identity.sh --apk /
# --apk-build / --apk-log shows the equality after each rebuild.
#
# Evidence for the pin (docs/v35/AND-ID.md section 3; core series = 3.5 CORE-35, 0004 ca529af8 / 0005 7d03c778):
#   * rec8 (FreeBIOS, 8 stations, 89,515 ticks): andbench (android/bench, the desktop core tree, A64 JIT fm0) on the Redmi A5
#     and on this Mac: 15/15 checkpoints SAME, every field equal to the published a64jit row (game 00d8d011a3f6b474,
#     ts 78563d25698b48c1, 93,056 frames);
#   * real BIOS: a desktop room recording (2 stations, the owner's BIOS) played back by the Android TEST app on the Redmi
#     and by this Mac: rng, tick, scene, recs, objs and the WLWork hash equal on every set (ruling 133).
#
# Re-pin (only when a core patch changes; a desktop-only change needs nothing here):
#   1. tools/repo/fetch_core.sh --refresh; android/bench/build.sh OUT jit host-jit;
#   2. rec8 r1 on the phone and on this Mac (docs/v35/AND-ID.md section 5), every checkpoint and field SAME;
#   3. the real-BIOS room recording played on the phone and on this Mac, every set equal;
#   4. shasum -a 256 wp2/patches/*.patch into OCTO_ROOM_PINNED_SERIES, update OCTO_ROOM_EVIDENCE, reconfigure;
#      check_room_identity.sh --apk ... PASS.
#
# Inputs (set before include): OCTO_REPO, BLT2_RENDERER, BLT2_CHANNEL, ANDROID_ABI. Outputs:
#   OCTO_ROOM_MEMBER   ON/OFF
#   OCTO_ROOM_POLICY   lockstep (member) | strict (not a member): the caller passes it to app20 as BLT2_ENGINE_POLICY
#   OCTO_ROOM_NOTE     one line for the configure log and the app's start log

set(OCTO_ROOM_MEMBER OFF)
set(OCTO_ROOM_POLICY "strict")
set(OCTO_ROOM_NOTE "")

# ── the pin: the core series the device evidence covers (sha256, path relative to the repo root) ──
set(OCTO_ROOM_PINNED_SERIES
    "5b8b5eddfbf38c65da2e39fe28a294d0001307c6ccf1b761076907035a875f43  wp2/patches/0001-blt2-e6-layerA-seams-H1-runslice.patch"
    "3062ecedd341f45db4f7de59d68f48a97dbd1fc42436b72be2a8df87c145ca4a  wp2/patches/0002-macos-x86_64-jit-mmap.patch"
    "b46ea427491bd37520491d3192a7b36363306e4b2fd18f6674cbcbd0c3f2d69d  wp2/patches/0003-x64-jit-near-skips.patch"
    "ca529af8e7b18f56e2617af03c64d0b9166a0ee217c5bcd32d4803463a3a24a8  wp2/patches/0004-jit-fault-handler-chain.patch"
    "7d03c778ee2fad83489425d23ce82d7f914a00c203d0510848dc6bc652175b74  wp2/patches/0005-soft2d-threaded.patch"
    "76fd7dc8c521e40359f0401f188a20621e1691c5e813eacab62fcb09ce6ade7e  wp2/patches/0006-spu-music-effects-gain.patch"
    "84123eb395dda50df776d946b1339837c730655a63352f467c532f13ad63aa19  wp2/patches/0007-guest-bounds.patch")
set(OCTO_ROOM_EVIDENCE
    "3.5 CORE-35 series: Redmi A5 + this Mac andbench rec8 FreeBIOS A64 JIT fm0 15/15 SAME; real-BIOS room recording played on the Redmi = this Mac on every set (AND-ID); 3.5 SES-AYRI-1 0006 (host-side music / effects gains, emulated memory read only, savestate unchanged): desktop full-state frame gates battle 9000 + story 30000 frames, JIT and interpreter, gains 100/0, 0/100, forced split SAME as the series without 0006; replay of this series on the device pending; 3.7 X-GUVENLIK 0007 (bounds of what a guest program reaches): desktop full-state frame gates battle 9000 + story 30000 frames (27228 with 3D), JIT and interpreter, every frame SAME as the series without 0007, three real 3.6 recordings with equal digests (docs/v37/X-GUVENLIK.md); replay of this series on the device pending; 3.7 V-ADRES 0006: one comment line reworded (source of the table layout), every code line byte-identical (docs/v37/V-ADRES.md)")

option(OCTO_ROOM_CLASS "AND-ID: present the desktop room identity when the three conditions hold (OFF: own strict identity)" ON)
option(OCTO_ANDROID_FASTMEM_TEST
       "TEST only (AND-ID gate): compile the session with BLT2_ANDROID_FASTMEM_TEST (JIT fastmem on, fm1); never a room-class member" OFF)

function(_octo_room_series root out)
  file(GLOB _p RELATIVE "${root}" CONFIGURE_DEPENDS "${root}/wp2/patches/*.patch")
  list(SORT _p)
  set(_l "")
  foreach(p IN LISTS _p)
    file(SHA256 "${root}/${p}" _h)
    list(APPEND _l "${_h}  ${p}")
  endforeach()
  set(${out} "${_l}" PARENT_SCOPE)
endfunction()

function(_octo_room_decide)
  set(_why "")
  if(NOT OCTO_ROOM_CLASS)
    set(_why "switched off (-DOCTO_ROOM_CLASS=OFF)")
  elseif(NOT BLT2_RENDERER STREQUAL "soft")
    set(_why "renderer ${BLT2_RENDERER} (only the soft renderer is in the class)")
  elseif(DEFINED BLT2_MELONDS_DIR AND NOT "${BLT2_MELONDS_DIR}" STREQUAL "${OCTO_REPO}/melonDS-2.0")
    set(_why "core tree ${BLT2_MELONDS_DIR} is not the desktop tree ${OCTO_REPO}/melonDS-2.0")
  elseif(EXISTS "${OCTO_REPO}/android/patches")
    set(_why "android/patches exists (an Android-only core patch: the series is not the desktop's)")
  elseif(NOT ANDROID_ABI STREQUAL "arm64-v8a")
    set(_why "ABI ${ANDROID_ABI} (the class row is the A64 JIT)")
  elseif(DEFINED ENABLE_JIT AND NOT ENABLE_JIT)
    set(_why "the core JIT is switched off (ENABLE_JIT=OFF)")
  elseif(OCTO_ANDROID_FASTMEM_TEST OR "${CMAKE_CXX_FLAGS} ${CMAKE_C_FLAGS} ${CMAKE_CXX_FLAGS_RELEASE}" MATCHES "BLT2_ANDROID_FASTMEM_TEST")
    set(_why "JIT fastmem on (fm1 test build): not the A64 fm0 row")
  else()
    _octo_room_series("${OCTO_REPO}" _series)
    if(NOT "${_series}" STREQUAL "${OCTO_ROOM_PINNED_SERIES}")
      string(REPLACE ";" "\n  " _got "${_series}")
      message(WARNING "[octoblast][room-id] the core series differs from the room-class pin (android/android_room_class.cmake):\n"
                      "  ${_got}\nThe APK keeps its own strict identity and cannot join desktop rooms until the device replays re-pin it.")
      set(_why "core series differs from the pin")
    endif()
  endif()
  if(_why STREQUAL "")
    set(OCTO_ROOM_MEMBER ON PARENT_SCOPE)
    set(OCTO_ROOM_POLICY "lockstep" PARENT_SCOPE)
    set(OCTO_ROOM_NOTE "room-class member (desktop static, policy lockstep; soft, desktop core series = pin, A64 JIT fm0): ${OCTO_ROOM_EVIDENCE}"
        PARENT_SCOPE)
  else()
    set(OCTO_ROOM_MEMBER OFF PARENT_SCOPE)
    set(OCTO_ROOM_POLICY "strict" PARENT_SCOPE)
    set(OCTO_ROOM_NOTE "not a room-class member: ${_why}; own strict identity (desktop rooms refuse it: REJECT 4)" PARENT_SCOPE)
  endif()
endfunction()

if(OCTO_ANDROID_FASTMEM_TEST AND NOT BLT2_CHANNEL STREQUAL "test")
  message(FATAL_ERROR "OCTO_ANDROID_FASTMEM_TEST is a TEST-channel gate build only (channel ${BLT2_CHANNEL})")
endif()
_octo_room_decide()
message(STATUS "[octoblast][room-id] ${OCTO_ROOM_NOTE}")

# After add_subdirectory(app20): the core must really have the JIT compiled in when the build claims the A64 JIT row, and the
# fastmem test macro goes to the session (the only place that reads it). Call with the core target present.
function(octoblast_room_class_finish)
  get_target_property(_defs core INTERFACE_COMPILE_DEFINITIONS)
  if(OCTO_ROOM_MEMBER AND NOT "${_defs}" MATCHES "JIT_ENABLED")
    message(FATAL_ERROR "[octoblast][room-id] room-class member configured but the melonDS core has no JIT (JIT_ENABLED missing): "
                        "the class row is the A64 JIT")
  endif()
  if(OCTO_ANDROID_FASTMEM_TEST)
    target_compile_definitions(blt2_session PRIVATE BLT2_ANDROID_FASTMEM_TEST=1)
  endif()
endfunction()
