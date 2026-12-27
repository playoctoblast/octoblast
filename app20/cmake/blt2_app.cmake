# app20/cmake/blt2_app.cmake -- the real app target `blt2` (track A, owner's Mac only; BLT2_BUILD_APP=ON).
#
#   cmake -S app20 -B build-app20-a1-mac -DCMAKE_BUILD_TYPE=Release -DBLT2_BUILD_APP=ON
#   cmake --build build-app20-a1-mac -j8 --target blt2 session_ram_view_test session_soak
#
# blt2 = session/ (EngineSession, ram_view, the wp2/src copies) + the frozen wp2 inputs referenced IN PLACE
# (../wp2/net_src, ../wp2/shim, ../wp2/patches via the core guard, ../melonDS-2.0) + app/ + ui/ + the desktop host
# when host/desktop/main_desktop.cpp exists (track A2, cloud), else the CLI-only test host
# (tests/session_host/main_cli_only.cpp). Either way the same binary runs blt2_runner's command line (CLI mode).
#
# Three of the referenced files are Nintendo-derived and never in the repo (wp2/net_src/wm_hle.h, wm_hle.cpp,
# wm_ds_hle.cpp): a checkout without them stops here with the reason.
#
# BLT2_WM_LAYER (research/cleanroom-net; design notes, not public): "old" (the default until 3.5) = the layers above;
# "clean" = wp2/net_src_clean (the clean layers; an empty skeleton until P2-2 / P2-3), which builds WITHOUT the derived
# files: they are neither compiled nor hashed, even where they exist. The session sees the choice as
# BLT2_WM_LAYER_CLEAN (app20/session/wm_layer.h); the canonical identity text of a clean build carries "wm=clean"
# (session/net_identity.cpp) and its relay build hash its own salt, so old and clean stations never share a room.
# [CLEAN-TAK-2] the default is tools/pkg/wm_layer.sh's BLT2_WM_LAYER_DEFAULT (the one switch of packages, gates and developer
# trees; clean since 3.5, owner ruling 266); -DBLT2_WM_LAYER=old|clean always wins. A tree without that file defaults to clean.
set(_blt2_wm_default clean)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/pkg/wm_layer.sh")
  file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/pkg/wm_layer.sh" _blt2_wm_line REGEX "^BLT2_WM_LAYER_DEFAULT=(old|clean)$" LIMIT_COUNT 1)
  if(_blt2_wm_line)
    string(REGEX REPLACE "^BLT2_WM_LAYER_DEFAULT=" "" _blt2_wm_default "${_blt2_wm_line}")
  endif()
endif()
set(BLT2_WM_LAYER "${_blt2_wm_default}" CACHE STRING "WM layers A/C: old (the derived files, owner's Mac) | clean (wp2/net_src_clean)")
set_property(CACHE BLT2_WM_LAYER PROPERTY STRINGS old clean)
if(NOT BLT2_WM_LAYER MATCHES "^(old|clean)$")
  message(FATAL_ERROR "BLT2_WM_LAYER must be old or clean (got '${BLT2_WM_LAYER}')")
endif()
set(BLT2_WP2_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../wp2)
get_filename_component(BLT2_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)   # blt2-2.0/
set(BLT2_NET_CLEAN ${BLT2_WP2_DIR}/net_src_clean)
if(BLT2_WM_LAYER STREQUAL "clean")
  set(_wm_needed ${BLT2_NET_CLEAN}/clean_layers.h ${BLT2_NET_CLEAN}/station.cpp ${BLT2_NET_CLEAN}/share.cpp)
  message(STATUS "app20: WM layers = clean (wp2/net_src_clean; the derived files are not used)")
else()
  set(_wm_needed ${BLT2_WP2_DIR}/net_src/wm_hle.cpp ${BLT2_WP2_DIR}/net_src/wm_hle.h ${BLT2_WP2_DIR}/net_src/wm_ds_hle.cpp)
endif()
foreach(_needed ${_wm_needed} ${BLT2_WP2_DIR}/cmake/blt2_identity.cmake)
  if(NOT EXISTS ${_needed})
    message(FATAL_ERROR
      "BLT2_BUILD_APP=ON needs ${_needed}, which does not exist in this checkout.\n"
      "The real app builds on the owner's Mac only (track A); in the cloud build ui_host and app_tests "
      "(or the clean layers: -DBLT2_WM_LAYER=clean).")
  endif()
endforeach()
if(NOT BLT2_HAVE_SDL2)
  message(FATAL_ERROR "BLT2_BUILD_APP=ON needs SDL2 (brew install sdl2)")
endif()

# ── frozen inputs: hash-checked against the phase-5a freeze (docs/evidence/phase5/build/identity_sources_sha256.txt,
#    local only); a mismatch means somebody edited a frozen file
set(_freeze ${BLT2_ROOT_DIR}/docs/evidence/phase5/build/identity_sources_sha256.txt)
# [v22-party] a deliberate net_src change records its new hashes in wp2/NET_SRC_SHA256.txt (in git) in the same commit
# (v2.2: the wmnet PARTY_INPUT seam, docs/V22_PARTY_NET.md 8a); for the net_src files it names, that list wins over the
# phase-5a freeze, so the check still catches an edit nobody recorded
set(_netlist ${BLT2_WP2_DIR}/NET_SRC_SHA256.txt)
if(EXISTS ${_netlist})
  file(STRINGS ${_netlist} _nlines)
  foreach(l IN LISTS _nlines)
    if(l MATCHES "^([0-9a-f]+)  ([A-Za-z0-9_.]+)$")
      set(_net_want_${CMAKE_MATCH_2} ${CMAKE_MATCH_1})
    endif()
  endforeach()
endif()
if(EXISTS ${_freeze})
  file(STRINGS ${_freeze} _flines)
  set(_fchecked 0)
  foreach(l IN LISTS _flines)
    if(l MATCHES "^([0-9a-f]+)  ((net_src|shim|patches|cmake)/.+)$")
      set(_want ${CMAKE_MATCH_1})
      set(_rel ${CMAKE_MATCH_2})
      if(_rel MATCHES "^net_src/(.+)$")   # (two steps: ${CMAKE_MATCH_1} in the same if() would be the outer match's)
        set(_nf ${CMAKE_MATCH_1})
        if(DEFINED _net_want_${_nf})
          set(_want ${_net_want_${_nf}})
        endif()
        if(BLT2_WM_LAYER STREQUAL "clean" AND _nf MATCHES "^wm_(hle|ds_hle)\\.")
          continue()   # a clean build never reads the old layers' files
        endif()
      endif()
      file(SHA256 ${BLT2_WP2_DIR}/${_rel} _got)
      if(NOT _got STREQUAL _want)
        message(FATAL_ERROR "frozen wp2 input changed: wp2/${_rel} (sha256 ${_got}, freeze ${_want})")
      endif()
      math(EXPR _fchecked "${_fchecked} + 1")
    endif()
  endforeach()
  message(STATUS "app20: ${_fchecked} frozen wp2 inputs match the phase-5a freeze")
else()
  message(STATUS "app20: freeze list ${_freeze} not present (fresh clone): frozen-input check skipped")
endif()

# ── melonDS core (906e9eb + wp2/patches), as wp2/CMakeLists.txt ───────────
enable_language(C)
enable_language(ASM)
set(BLT2_MELONDS_DIR "${BLT2_ROOT_DIR}/melonDS-2.0" CACHE PATH "melonDS 906e9eb with the wp2/patches/*.patch series applied")
set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
# SW-2D S2: BLT2_RENDERER=gl builds the separate GL core tree (906e9eb + wp2/patches + wp2/patches-gl, made by
# tools/repo/fetch_core.sh --gl) with the OpenGL renderer; soft builds use melonDS-2.0 without it, as before.
# BLT2_CORE_TREE is the tree this build uses everywhere below (sources, include path, identity core guard).
if(BLT2_RENDERER STREQUAL "gl")
  set(BLT2_MELONDS_GL_DIR "${BLT2_ROOT_DIR}/melonDS-2.0-gl" CACHE PATH
      "melonDS 906e9eb + wp2/patches + wp2/patches-gl (tools/repo/fetch_core.sh --gl)")
  if(NOT EXISTS "${BLT2_MELONDS_GL_DIR}/src/GPU2D_OpenGL.cpp" OR NOT EXISTS "${BLT2_MELONDS_GL_DIR}/src/frontend/glad/glad.c")
    message(FATAL_ERROR "BLT2_RENDERER=gl needs the GL core tree at ${BLT2_MELONDS_GL_DIR}: run tools/repo/fetch_core.sh --gl")
  endif()
  set(BLT2_CORE_TREE "${BLT2_MELONDS_GL_DIR}")
  set(ENABLE_OGLRENDERER ON CACHE BOOL "" FORCE)
  # the core's PlatformOGL.h default for this macro carries escaped quotes; every target that includes a core GL
  # header needs the same definition (as sw2d/runner_gl and sw2d/differ)
  add_compile_definitions(MELONDS_GL_HEADER=\"frontend/glad/glad.h\")
else()
  set(BLT2_CORE_TREE "${BLT2_MELONDS_DIR}")
  set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
endif()
set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
if(IOS)   # [IOS-OS] iOS: no JIT is compiled (no executable memory for an app); the engine is the interpreter everywhere
  set(ENABLE_JIT OFF CACHE BOOL "Enable JIT recompiler" FORCE)
else()
  set(ENABLE_JIT ON CACHE BOOL "Enable JIT recompiler")
endif()
# ruling 30: the macOS x86_64 slice has the JIT too (with the UNthreaded soft renderer). melonDS-2.0's CMakeLists turns the
# JIT OFF on x86_64 macOS unless MELONDS_MACOS_X64_JIT is ON (its own default is ON with the blt2 x64jit patch; forced here
# so a stale cache or another default can never give the x86_64 slice an interpreter-only build)
set(MELONDS_MACOS_X64_JIT ON CACHE BOOL "Allow the JIT on x86_64 macOS (blt2 x64jit patch, ruling 30)" FORCE)
add_subdirectory(${BLT2_CORE_TREE} melonds EXCLUDE_FROM_ALL)
get_target_property(_core_ifdefs core INTERFACE_COMPILE_DEFINITIONS)
if(APPLE AND NOT IOS AND NOT "${_core_ifdefs}" MATCHES "JIT_ENABLED")
  message(FATAL_ERROR "the melonDS core was configured WITHOUT the JIT on macOS (${CMAKE_OSX_ARCHITECTURES}): ruling 30 wants the JIT "
                      "in both slices; the class identity of an interpreter-only slice would differ")
endif()
find_package(Threads REQUIRED)

set(BLT2_NET ${BLT2_WP2_DIR}/net_src)
if(NOT TARGET blt2_wmnet)   # track A2's stub build defines the same target (same sources, in place)
  add_library(blt2_wmnet STATIC ${BLT2_NET}/wm_net.cpp ${BLT2_NET}/wm_net_codec.cpp ${BLT2_NET}/wm_net_crypto.cpp
              ${BLT2_NET}/wm_net_impair.cpp ${BLT2_NET}/wm_net_link.cpp)
  target_include_directories(blt2_wmnet PUBLIC ${BLT2_NET})
  target_link_libraries(blt2_wmnet PUBLIC Threads::Threads)
  if(WIN32)
    target_link_libraries(blt2_wmnet PUBLIC ws2_32 bcrypt winmm)
  endif()
  set_target_properties(blt2_wmnet PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
endif()

# ── the main() of blt2 ────────────────────────────────────────────────────
# With track A2's host merged, app20/CMakeLists.txt (included before this file) defines blt2_host_desktop
# (host/desktop/* except main, compiled with BLT2_SESSION_STUB=0 when -DBLT2_SESSION_STUB=OFF): blt2 is then
# main_desktop.cpp + blt2_host_desktop + blt2_session, as A2's report 4 describes.
set(BLT2_HOST_MAIN ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/main_desktop.cpp)
if(TARGET blt2_host_desktop AND EXISTS ${BLT2_HOST_MAIN})
  set(BLT2_HOST_SOURCES ${BLT2_HOST_MAIN})
  set(BLT2_HOST_KIND "desktop (blt2_host_desktop, track A2)")
elseif(EXISTS ${BLT2_HOST_MAIN})
  file(GLOB BLT2_HOST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/*.cpp)
  set(BLT2_HOST_KIND "desktop")
else()
  set(BLT2_HOST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_host/main_cli_only.cpp)
  set(BLT2_HOST_KIND "cli-only (host/desktop not in this tree yet)")
endif()
message(STATUS "app20: blt2 host = ${BLT2_HOST_KIND}")

# ── network identity v3 of the app (U3_PLAN 6, PLAN 8.1 ruling 37 = option R) ──────────────────────
# Static part: the wp2 identity script (referenced in place, unchanged) over, relative to blt2-2.0/:
#   app20/session/**, app20/host/**, app20/app/** (sources and CMake/text files, not *.md; without host/switch/** and
#   session/switch/**, which only the Switch build compiles: G06 fix F13, so a Switch-only change never changes the
#   desktop identity; the Switch has its own strict identity, host/switch/switch_identity.cmake), the blt2 main when it
#   comes from tests/, app20/CMakeLists.txt, app20/cmake/blt2_app.cmake, app20/cmake/blt2_identity_scope.cmake,
#   wp2/net_src/*, wp2/shim/*.h, wp2/patches/*.patch (also the core guard), wp2/cmake/blt2_identity.cmake,
#   + the pinned core commit + the engine policy.
# Option F (BLT2_IDENTITY_UI=ON) adds the text files of app20/ui/**, app20/assets/** and app20/third_party/imgui/**
# (binary assets -- PNG, TTF -- are not readable by the text-hashing script; see docs/U3_A1_SESSION.md).
set(BLT2_ENGINE_POLICY "lockstep" CACHE STRING "engine identity policy: strict | lockstep | lockstep-test")
set_property(CACHE BLT2_ENGINE_POLICY PROPERTY STRINGS strict lockstep lockstep-test)
if(NOT BLT2_ENGINE_POLICY MATCHES "^(strict|lockstep|lockstep-test)$")
  message(FATAL_ERROR "BLT2_ENGINE_POLICY must be strict, lockstep or lockstep-test")
endif()
set(BLT2_CORE_COMMIT "906e9ebb27da8c6a715cd7abab4abfe8a8d29427")
set(_txt_ext "\\.(cpp|h|hpp|c|mm|cmake|inl)$|/CMakeLists\\.txt$")
set(_id_app "")
set(_scope_dirs app20/session app20/host app20/app)
if(BLT2_IDENTITY_UI)
  list(APPEND _scope_dirs app20/ui app20/assets app20/third_party/imgui)
  set(BLT2_IDENTITY_SCOPE "F")
else()
  set(BLT2_IDENTITY_SCOPE "R")
endif()
foreach(d IN LISTS _scope_dirs)
  file(GLOB_RECURSE _f RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_ROOT_DIR}/${d}/*)
  list(FILTER _f INCLUDE REGEX "${_txt_ext}")
  list(FILTER _f EXCLUDE REGEX "session_stub\\.cpp$")   # the cloud stub is never part of this binary
  list(FILTER _f EXCLUDE REGEX "^app20/(host|session)/switch/")   # G06 fix F13: Switch-only, never in this binary
  list(APPEND _id_app ${_f})
endforeach()
if(NOT EXISTS ${BLT2_HOST_MAIN})
  list(APPEND _id_app app20/tests/session_host/main_cli_only.cpp)
endif()
file(GLOB _id_net RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_NET}/*.cpp ${BLT2_NET}/*.h)
if(BLT2_WM_LAYER STREQUAL "clean")
  # clean: the old layers' files are not inputs (not compiled; absent outside the owner's tree), the clean ones are
  list(FILTER _id_net EXCLUDE REGEX "/wm_(hle|ds_hle)\\.(cpp|h)$")
  file(GLOB _id_net_clean RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_NET_CLEAN}/*.cpp ${BLT2_NET_CLEAN}/*.h)
  list(APPEND _id_net ${_id_net_clean})
endif()
file(GLOB _id_shim RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_WP2_DIR}/shim/*.h)
file(GLOB _id_patches RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_WP2_DIR}/patches/*.patch)
list(SORT _id_app)
list(SORT _id_net)
list(SORT _id_shim)
list(SORT _id_patches)
if(BLT2_RENDERER STREQUAL "gl")
  # SW-2D S2: the GL core patch joins the static part and the core guard (the GL tree must be exactly 0001..0005);
  # the guest part says renderer=gl (session/emu_session.cpp make_args)
  file(GLOB _id_glpatches RELATIVE ${BLT2_ROOT_DIR} CONFIGURE_DEPENDS ${BLT2_WP2_DIR}/patches-gl/*.patch)
  list(SORT _id_glpatches)
  list(APPEND _id_patches ${_id_glpatches})
endif()
set(_id_rel ${_id_app} ${_id_net} ${_id_shim} ${_id_patches}
    app20/CMakeLists.txt app20/cmake/blt2_app.cmake app20/cmake/blt2_identity_scope.cmake wp2/cmake/blt2_identity.cmake)
list(REMOVE_DUPLICATES _id_rel)
list(LENGTH _id_rel _id_n)
list(JOIN _id_rel "|" _id_files)
list(JOIN _id_patches "|" _id_patch_list)
set(_id_dir ${CMAKE_BINARY_DIR}/identity)
file(MAKE_DIRECTORY ${_id_dir})
string(REPLACE ";" "\n" _id_list_txt "${_id_rel}")
file(WRITE ${CMAKE_BINARY_DIR}/identity_files.txt
     "# app20 static identity inputs (option ${BLT2_IDENTITY_SCOPE}), relative to blt2-2.0/\n${_id_list_txt}\n")
message(STATUS "app20: static identity over ${_id_n} files (option ${BLT2_IDENTITY_SCOPE}, policy ${BLT2_ENGINE_POLICY})")
add_custom_target(blt2_app_static_identity
    COMMAND ${CMAKE_COMMAND} -DROOT=${BLT2_ROOT_DIR} -DFILES=${_id_files}
            -DCORE_NAME=melonDS -DCORE_COMMIT=${BLT2_CORE_COMMIT} -DCORE_DIR=${BLT2_CORE_TREE}
            -DCORE_PATCHES=${_id_patch_list} -DENGINE_POLICY=${BLT2_ENGINE_POLICY}
            -DOUT=${_id_dir}/blt2_static_identity.h
            -P ${BLT2_WP2_DIR}/cmake/blt2_identity.cmake
    BYPRODUCTS ${_id_dir}/blt2_static_identity.h
    COMMENT "blt2 app static network identity"
    VERBATIM)
# [REPLAY-SIMID] the simulation static (cmake/blt2_sim_identity.cmake; docs/v35/REPLAY-SIMID.md): what recordings are keyed
# by. Its own file list (IN files, with reasons), the same hashing rules, written to <build>/sim_identity_files.txt.
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_sim_identity.cmake)
if(BLT2_RENDERER STREQUAL "gl")
  blt2_sim_identity_files(${BLT2_ROOT_DIR} ON _sim_rel)
else()
  blt2_sim_identity_files(${BLT2_ROOT_DIR} OFF _sim_rel)
endif()
list(LENGTH _sim_rel _sim_n)
list(JOIN _sim_rel "|" _sim_files)
string(REPLACE ";" "\n" _sim_list_txt "${_sim_rel}")
file(WRITE ${CMAKE_BINARY_DIR}/sim_identity_files.txt
     "# app20 simulation static inputs (cmake/blt2_sim_identity.cmake), relative to blt2-2.0/\n${_sim_list_txt}\n")
message(STATUS "app20: simulation static over ${_sim_n} files (REPLAY-SIMID)")
add_custom_target(blt2_app_sim_identity
    COMMAND ${CMAKE_COMMAND} -DROOT=${BLT2_ROOT_DIR} -DFILES=${_sim_files} -DCORE_COMMIT=${BLT2_CORE_COMMIT}
            -DENGINE_POLICY=${BLT2_ENGINE_POLICY} -DOUT=${_id_dir}/blt2_sim_identity.h
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_sim_identity.cmake
    BYPRODUCTS ${_id_dir}/blt2_sim_identity.h
    COMMENT "blt2 app simulation static (REPLAY-SIMID)"
    VERBATIM)

# ── session/ ──────────────────────────────────────────────────────────────
file(GLOB BLT2_SESSION_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/session/*.cpp)
list(FILTER BLT2_SESSION_SOURCES EXCLUDE REGEX "session_stub\\.cpp$")   # the cloud stub (track A2) is never linked here
list(FILTER BLT2_SESSION_SOURCES EXCLUDE REGEX "/gl_api\\.cpp$")        # SW-2D S2: in blt2_glapi (gl builds only)
# [3.7 V-SABIT, ruling 353] the session's debug tap (session/seam_tap.h): a developer tracer kept outside the published
# source (tools/devtrace/, tests only) implements it when that folder exists; otherwise session/seam_tap_null.cpp keeps
# every hook inert. Not a room or simulation identity input either way (tools/ is in neither list).
option(BLT2_DEVTRACE "link the developer tracer of app20/tools/devtrace/ when it is present (tests only)" ON)
file(GLOB _devtrace_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/devtrace/*.cpp)
if(BLT2_DEVTRACE AND _devtrace_sources)
  list(FILTER BLT2_SESSION_SOURCES EXCLUDE REGEX "/seam_tap_null\\.cpp$")
  list(APPEND BLT2_SESSION_SOURCES ${_devtrace_sources})
  message(STATUS "app20: debug tap = developer tracer (tools/devtrace)")
else()
  message(STATUS "app20: debug tap = inert (session/seam_tap_null.cpp)")
endif()
if(BLT2_WM_LAYER STREQUAL "clean")
  # P2-4 b (CLEAN-P2-2-JUDGE1): every top-level .cpp of the clean layers, so that their files can be split without a
  # build-file edit (unit tests live in net_src_clean/tests/ and are never globbed here)
  file(GLOB _wm_sources CONFIGURE_DEPENDS ${BLT2_NET_CLEAN}/*.cpp)
else()
  set(_wm_sources ${BLT2_NET}/wm_hle.cpp ${BLT2_NET}/wm_ds_hle.cpp)
endif()
add_library(blt2_session STATIC ${BLT2_SESSION_SOURCES} ${_id_dir}/blt2_static_identity.h
            ${_wm_sources} ${BLT2_NET}/sha1.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/spect/splr.cpp)   # [SEY-8] the spectator lane's SPLR v1 decoder (SEY-6)
add_dependencies(blt2_session blt2_app_static_identity blt2_app_sim_identity)   # [REPLAY-SIMID] + the sim static
# [v22-replay] layer C's replay hook (docs/V22_REPLAY_WIRE.md, request R1): replay PLAYBACK is compiled in only when the
# Nintendo-derived wm_ds_hle.cpp (never in git; the main session applies R1 to it) defines nds_wm_ds_replay_begin.
# Recording works either way. An edit of that file re-runs the configure. (The clean layer C: playback since P2-3.)
target_compile_definitions(blt2_app PRIVATE BLT2_APP_WM_LAYER="${BLT2_WM_LAYER}")   # [CLEAN-TAK-2] R-3: the layer on Hakkında / Gelişmiş and in the log
set(_blt2_lc_replay "")
if(BLT2_WM_LAYER STREQUAL "clean")
  target_compile_definitions(blt2_session PRIVATE BLT2_WM_LAYER_CLEAN=1)
  set(_blt2_lc_replay ON)   # P2-3: the clean layer C has replay playback (share_replay_begin)
else()
  file(STRINGS ${BLT2_NET}/wm_ds_hle.cpp _blt2_lc_replay REGEX "nds_wm_ds_replay_begin")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BLT2_NET}/wm_ds_hle.cpp)
endif()
if(_blt2_lc_replay)
  target_compile_definitions(blt2_session PRIVATE BLT2_LAYERC_REPLAY=1)
  message(STATUS "app20: layer C carries the replay hook (R1): replay playback on")
else()
  message(STATUS "app20: layer C has no replay hook (docs/V22_REPLAY_WIRE.md R1): replays record, playback is off")
endif()
if(BLT2_ENGINE_POLICY MATCHES "^lockstep")
  target_compile_definitions(blt2_session PRIVATE BLT2_ENGINE_POLICY_LOCKSTEP=1)
endif()
if(BLT2_ENGINE_POLICY STREQUAL "lockstep-test")
  target_compile_definitions(blt2_session PRIVATE BLT2_ENGINE_POLICY_TEST=1)
endif()
target_compile_definitions(blt2_session PRIVATE BLT2_IDENTITY_SCOPE="${BLT2_IDENTITY_SCOPE}")
# [v3 app polish, VP-3] the channel's compile definitions (BLT2_CHANNEL_LIVE, BLT2_V3_SETUP) for the CLI window's title in
# session/sdl_io.cpp; definitions only, so no hashed file differs between the channels
target_link_libraries(blt2_session PRIVATE blt2_channel)
# shim first: the runner headers layer A/C include resolve to wp2/shim; session/ before the identity dir:
# session/wm_net_identity.h is the 2.0 mapping (as wp2/src in wp2/CMakeLists.txt); app20/ for "session/..." / "ui/..."
target_include_directories(blt2_session PRIVATE ${BLT2_WP2_DIR}/shim ${BLT2_NET}
    ${CMAKE_CURRENT_SOURCE_DIR}/session ${BLT2_CORE_TREE}/src ${_id_dir})
if(BLT2_WM_LAYER STREQUAL "clean")
  target_include_directories(blt2_session PRIVATE ${BLT2_NET_CLEAN})
endif()
target_include_directories(blt2_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(blt2_session PUBLIC core blt2_wmnet blt2_sdl2)
# [DURUM-CEKIRDEK] the state containers (session/durum_box.cpp): the vendored zstd (blt2_zstd, app20/CMakeLists.txt)
target_link_libraries(blt2_session PRIVATE blt2_zstd)
if(BLT2_RENDERER STREQUAL "gl")
  # SW-2D S2: the GL renderer seam (session/emu_session.cpp [sw2d-s2]), the core's glad and app20's readback helper
  enable_language(C)
  target_sources(blt2_session PRIVATE ${BLT2_CORE_TREE}/src/frontend/glad/glad.c)
  target_compile_definitions(blt2_session PRIVATE BLT2_RENDERER_GL=1)
  target_link_libraries(blt2_session PUBLIC blt2_glapi ${CMAKE_DL_LIBS})
endif()
if(WIN32)
  target_link_libraries(blt2_session PUBLIC ws2_32 avrt)   # [v22-prio] avrt: MMCSS "Games" (session/emu_thread_prio.cpp)
endif()
set_target_properties(blt2_session PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

# ── the app ───────────────────────────────────────────────────────────────
add_executable(blt2 ${BLT2_HOST_SOURCES})
if(TARGET blt2_host_desktop)
  target_link_libraries(blt2 PRIVATE blt2_host_desktop)
endif()
target_link_libraries(blt2 PRIVATE blt2_session blt2_app blt2_ui blt2_imgui_sdl)
target_include_directories(blt2 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
# the host stays C++17 like the rest of app20 (A2's main_desktop.cpp uses path::u8string() as std::string, which
# C++20 turns into std::u8string); session/ is C++20 inside blt2_session and its header is C++17-clean
if(EXISTS ${BLT2_HOST_MAIN})
  target_compile_definitions(blt2 PRIVATE BLT2_DEFAULT_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
endif()

# ── tests (session_*) ─────────────────────────────────────────────────────
# ram_view against recorded RAM ranges: the recordings are ROM-derived and never in git; the test reads them from
# BLT2_RAM_RECORDINGS (an extracted docs/evidence/u3/ram/recordings_runA.tar.xz) and skips without it.
add_executable(session_ram_view_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_ram_view/ram_view_test.cpp
               ${CMAKE_CURRENT_SOURCE_DIR}/session/ram_view.cpp ${CMAKE_CURRENT_SOURCE_DIR}/session/v22_ram.cpp)
target_include_directories(session_ram_view_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME session_ram_view COMMAND session_ram_view_test)
# [v22-prio] the emulation thread's scheduling class (session/emu_thread_prio.cpp, docs/V22_PRIO.md) on this machine
add_executable(session_prio_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_prio/prio_test.cpp
               ${CMAKE_CURRENT_SOURCE_DIR}/session/emu_thread_prio.cpp)
target_include_directories(session_prio_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(session_prio_test PRIVATE blt2_sdl2 Threads::Threads)
if(WIN32)
  target_link_libraries(session_prio_test PRIVATE avrt)
endif()
add_test(NAME session_prio COMMAND session_prio_test)
# [SEY-8] the spectator lane's records, HELLO, SPEC_REQ and the watch identity against SEY_PROTOCOL.md appendix A.4 / A.5
add_executable(session_spect_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_spect/spect_test.cpp
               ${CMAKE_CURRENT_SOURCE_DIR}/session/spect_link.cpp ${CMAKE_CURRENT_SOURCE_DIR}/spect/splr.cpp ${BLT2_NET}/sha1.cpp)
target_include_directories(session_spect_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${BLT2_NET})
target_link_libraries(session_spect_test PRIVATE blt2_wmnet Threads::Threads)
set_target_properties(session_spect_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if(WIN32)
  target_link_libraries(session_spect_test PRIVATE ws2_32)
endif()
add_test(NAME session_spect COMMAND session_spect_test)
# [3.5 SES-AYRI-1] the music / effects split of the core's mixer (wp2/patches/0006) on a real SPU with synthetic samples and a
# synthetic sound-driver work area (no ROM): bit-exact at unity, class silence, sticky tails, state untouched
add_executable(session_mixsplit_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_mixsplit/mixsplit_test.cpp)
target_include_directories(session_mixsplit_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(session_mixsplit_test PRIVATE blt2_session)
set_target_properties(session_mixsplit_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
add_test(NAME session_mixsplit COMMAND session_mixsplit_test)
# R1 soak (needs the ROM and a relay; driven by tests/session_soak/run_soak.py, not CTest)
add_executable(session_soak ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_soak/soak.cpp)
target_link_libraries(session_soak PRIVATE blt2_session)
set_target_properties(session_soak PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
