# app20/cmake/blt2_sim_identity.cmake -- [REPLAY-SIMID] the SIMULATION identity of a build (docs/v35/REPLAY-SIMID.md).
#
# 23 Nov 2026: a new version alone must not make replays unplayable, because they record keys and not memory. A match
# recording holds inputs (sets, keys) and savestate seeds, so whether it plays depends only on the code that turns those
# inputs into the emulated game's state, not on the screens and menus around it. The ROOM identity (who may share a room:
# blt2_app.cmake, option R) is NOT changed by this file; recordings are keyed by this narrower identity instead.
#
# The simulation static ("sim static") hashes, with the room identity's rules (path, LF-normalised length, LF-normalised
# content; wp2/cmake/blt2_identity.cmake), the files listed below + the pinned core commit + the engine policy. The
# session then combines it with the class's guest lines (engine/JIT, renderer, pins, BIOS and firmware hashes) and the ROM
# (session/sim_identity.cpp): that is the simulation identity a recording carries.
#
# Classification (every file under the WATCHED directories must be IN or OUT here; ctest sim_identity_scope fails on an
# unclassified file, and pins the OUT directory list, so the list cannot rot silently):
#   IN  = can change the emulated state for the same recorded input: writes emulated memory, loads/validates the state the
#         replay starts from, feeds the recorded input to the console, or decides which frame consumes which set.
#   OUT = presentation, lobby, settings, strings, events, voice, logging, timing/pacing, or input that replay and rebuild
#         sessions never feed to the console (emu_session.cpp set_input_blocked: "local keys never play").
# The reasons per file are in docs/v35/REPLAY-SIMID.md section 2; the short form is next to each entry.
#
# Used by: cmake/blt2_app.cmake (desktop, Windows, Android, iOS), host/switch/switch_room_class.cmake (the Switch, desktop
# rules as for its room class) and ps4/cmake/ps4_core_guard.cmake. Script mode (-P) computes the hash (see the end).

# ── IN: whole directories (every file of the pattern is IN, a new file joins automatically) ──
set(BLT2_SIM_IN_GLOBS
    wp2/net_src/*.cpp wp2/net_src/*.h   # layers A and C + the transport: they write the sets into emulated memory
    wp2/shim/*.h                        # the HLE shims layer A/C run on
    wp2/patches/*.patch)                # the core patch series (the core commit is in the hash text)
set(BLT2_SIM_IN_GLOBS_GL wp2/patches-gl/*.patch)   # gl builds only (as the room identity)

# ── IN: single files ──
set(BLT2_SIM_IN_FILES
    app20/cmake/blt2_app.cmake            # builds the core and the session library (compile definitions, core options)
    app20/cmake/blt2_sim_identity.cmake   # this definition itself
    app20/session/adapter.cpp             # layer A's H1 seams: ARM7/ARM9 bus writes
    app20/session/adapter.h
    app20/session/durum.cpp               # [DURUM-CEKIRDEK] loads a host's state into a live session, hands sets again
    app20/session/durum.h
    app20/session/durum_box.cpp           # [DURUM-CEKIRDEK] the state container: which states open (identity, caps, sha256)
    app20/session/durum_box.h
    app20/session/durum_link.cpp          # [DURUM-UYGULAMA] the seed agent: which containers reach the core's load (sha256, pairing)
    app20/session/durum_link.h
    app20/session/emu_session.cpp         # console set-up, boot, RTC, seed load, publish_input, botseat and namer writes
    app20/session/gec_seats.h             # [GEC-1] which empty seats botseat rule A turns human (none in a team match)
    app20/session/net_identity.cpp        # the class's guest pins (engine/JIT class, renderer, rtc, bios/firmware hashes)
    app20/session/net_identity.h
    app20/session/party.cpp               # Party's virtual stations and their set composition
    app20/session/party.h
    app20/session/platform_runner.cpp     # the core's Platform callbacks (files, mic, threads the core runs on)
    app20/session/replay.cpp              # recording and playback: seeds, which frame consumes which set, the input stream
    app20/session/replay.h
    app20/session/save_file.cpp           # the cartridge backup memory a console boots with (rebuilds start from boot)
    app20/session/save_file.h
    app20/session/save_pending.h
    app20/session/sim_identity.cpp        # how this identity is put together
    app20/session/sim_identity.h
    app20/session/spect_link.cpp          # server replays and rebuilds: the stored file's records handed to the rebuild
    app20/session/spect_link.h
    app20/session/spect_session.cpp       # the rebuild console (server replays, spectators, return, takeover): RAM writes
    app20/session/spect_session.h
    app20/session/state_guard.cpp         # which savestate seeds load
    app20/session/state_guard.h
    app20/session/v22_ram.cpp             # the profile-name rule's RAM writes (ProfileNamer), the addresses botseat uses
    app20/session/v22_ram.h
    app20/session/wm_net_identity.h       # the identity layer A reads
    app20/session/wm_layer.h              # [cleanroom] which layers A/C the session calls (BLT2_WM_LAYER old | clean)
    app20/spect/splr.cpp                  # the SPLR decoder: a stored server replay's sets
    app20/spect/splr.h)

# ── OUT: single files of the watched directories ──
set(BLT2_SIM_OUT_FILES
    app20/session/README.md               # text
    app20/session/audio_gain.h            # host-side volume after the SPU
    app20/session/auto_walk.cpp           # live-only key walk (off in replay/rebuild sessions; its keys are in the sets)
    app20/session/auto_walk.h
    app20/session/debug_net.cpp           # test debug port (local input: never played in replay/rebuild sessions)
    app20/session/debug_net.h
    app20/session/ds_trace.cpp            # [3.6 H-IZ-GUNLUK] the clean layer's NDS_WMNET_DS_TRACE: writes its own file from what the mirror reports, reads no emulated state
    app20/session/ds_trace.h
    app20/session/emu_thread_prio.cpp     # thread scheduling class
    app20/session/emu_thread_prio.h
    app20/session/frame_logs.cpp          # frame and hitch logs
    app20/session/frame_logs.h
    app20/session/gl_api.cpp              # GL entry points (the GL renderer is core code: wp2/patches-gl, IN for gl builds)
    app20/session/gl_api.h
    app20/session/gl_consts.h
    app20/session/gl_readback.h           # read-only pixel readback
    app20/session/seam_tap.h              # [3.7 V-SABIT] debug tap declarations (tests only): a tracer reads, never writes emulated state
    app20/session/seam_tap_null.cpp       # the inert tap: does nothing
    app20/session/karne_ram.cpp           # Maç Karnesi tally: read-only
    app20/session/karne_ram.h
    app20/session/durum_app.cpp           # [DURUM-UYGULAMA] the app blob (karne + bets' text): read-only data next to the state
    app20/session/durum_app.h
    app20/session/net_late.h              # late fill icon and pacer catch-up (timing; the substitute records are in the sets)
    app20/session/ram_view.cpp            # overlay RAM reads: read-only
    app20/session/sdl_io.cpp              # CLI window, keyboard, audio device (local input, presentation)
    app20/session/sdl_io.h
    app20/session/session_api.h           # declarations of the session seam (behaviour lives in the IN files)
    app20/session/session_stub.cpp        # the cloud stub, never in the real binary
    app20/session/spect_own_check.h       # [CLEAN-TAK-2] REJOIN-L2's own-record check of a rebuild: compares records, ends a view; never writes emulated state
    app20/session/voice_mix_hook.h        # voice mixing after the game's audio
    app20/session/xd_lock.h               # [3.7 X-60HZ] when a frame starts and how the sound is resampled (time only)
    app20/spect/CMakeLists.txt            # test targets
    app20/spect/lobby_spect.cpp           # lobby side of spectating (who may watch), not the rebuild
    app20/spect/lobby_spect.h)

# ── the watched directories (every file directly in them must be IN or OUT above) ──
set(BLT2_SIM_WATCHED_DIRS app20/session app20/spect)

# ── OUT: whole directories (pinned by ctest sim_identity_scope; a new app20/ directory must be classified here) ──
#   app20/app          the app state machine, menus, lobby, settings, replay list/file container (format_rev decides it)
#   app20/assets app20/third_party app20/ui app20/present app20/sfx app20/voice   presentation and sound
#   app20/host         window, input routing (replay/rebuild sessions never play local keys), platform services
#   app20/lansrv       the in-app LAN server: it composes the sets BEFORE they are recorded (statue, late fill, L)
#   app20/session/switch   Switch forks of save_file/sdl_io (the desktop rules apply everywhere, as for the room class)
#   app20/spect/tests app20/tests app20/tools app20/cmake (except the two IN files)   tests and tools
set(BLT2_SIM_OUT_DIRS
    app20/app app20/assets app20/cmake app20/host app20/lansrv app20/present app20/sfx app20/third_party app20/tests
    app20/tools app20/ui app20/voice app20/session/switch app20/spect/tests)
# the files directly in app20/ (target lists, warning flags, the README): OUT
set(BLT2_SIM_OUT_TOP_FILES app20/CMakeLists.txt app20/README.md)

# blt2_sim_identity_files(<root = blt2-2.0/> <gl ON|OFF> <out var>): the IN list, sorted, relative to the root.
function(blt2_sim_identity_files root gl out)
  set(_l ${BLT2_SIM_IN_FILES})
  set(_globs ${BLT2_SIM_IN_GLOBS})
  if(gl)
    list(APPEND _globs ${BLT2_SIM_IN_GLOBS_GL})
  endif()
  foreach(g IN LISTS _globs)
    if(CMAKE_SCRIPT_MODE_FILE)   # ctest sim_identity_scope runs in script mode
      file(GLOB _f RELATIVE "${root}" "${root}/${g}")
    else()
      file(GLOB _f RELATIVE "${root}" CONFIGURE_DEPENDS "${root}/${g}")
    endif()
    list(APPEND _l ${_f})
  endforeach()
  # [cleanroom] a clean build (BLT2_WM_LAYER=clean; design notes, not public) neither compiles nor hashes the old
  # layers' files, even where they exist; its own layer files are IN (as for the room identity, blt2_app.cmake)
  if(DEFINED BLT2_WM_LAYER AND BLT2_WM_LAYER STREQUAL "clean")
    list(FILTER _l EXCLUDE REGEX "^wp2/net_src/wm_(hle|ds_hle)\\.(cpp|h)$")
    file(GLOB _fc RELATIVE "${root}" "${root}/wp2/net_src_clean/*.cpp" "${root}/wp2/net_src_clean/*.h")
    list(APPEND _l ${_fc})
  endif()
  list(REMOVE_DUPLICATES _l)
  list(SORT _l)
  set(${out} "${_l}" PARENT_SCOPE)
endfunction()

# ── script mode: cmake -DROOT=<blt2-2.0> -DFILES=<a|b|...> -DCORE_COMMIT=<40 hex> -DENGINE_POLICY=<p> -DOUT=<header> -P this
# The same per-file rules as wp2/cmake/blt2_identity.cmake; another first line, so the two hashes never collide.
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  foreach(v ROOT FILES CORE_COMMIT ENGINE_POLICY OUT)
    if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
      message(FATAL_ERROR "blt2_sim_identity: -D${v}=... missing")
    endif()
  endforeach()
  string(REPLACE "|" ";" _files "${FILES}")
  set(acc "blt2 simulation static v1\ncore=melonDS ${CORE_COMMIT}\npolicy=${ENGINE_POLICY}\n")
  set(n 0)
  foreach(f IN LISTS _files)
    if(NOT EXISTS "${ROOT}/${f}")
      message(FATAL_ERROR "blt2_sim_identity: ${ROOT}/${f} not found")
    endif()
    file(READ "${ROOT}/${f}" body)
    string(REPLACE "\r\n" "\n" body "${body}")
    string(LENGTH "${body}" len)
    string(APPEND acc "${f}\n${len}\n${body}\n")
    math(EXPR n "${n} + 1")
  endforeach()
  string(SHA256 h "${acc}")
  set(_hdr "#pragma once\n// generated by app20/cmake/blt2_sim_identity.cmake -- do not edit\n"
           "#define BLT2_SIM_STATIC \"${h}\"\n"
           "#define BLT2_SIM_STATIC_FILES ${n}\n")
  string(CONCAT _hdr ${_hdr})
  set(_old "")
  if(EXISTS "${OUT}")
    file(READ "${OUT}" _old)
  endif()
  if(NOT _old STREQUAL _hdr)
    file(WRITE "${OUT}" "${_hdr}")
    message(STATUS "blt2 simulation static ${h} (${n} files, policy ${ENGINE_POLICY})")
  endif()
endif()
