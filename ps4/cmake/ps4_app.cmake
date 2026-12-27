# ps4/cmake/ps4_app.cmake -- PS4-6: the REAL app (app20/*, the same code the Mac, Windows and Switch builds compile) built for the PS4.
#
# Included from ps4/CMakeLists.txt when -DPS4_BUILD_APP=ON with the PS4 toolchain file. It mirrors app20/host/switch/CMakeLists.txt
# (the Switch is the closest sibling: same shared sources, a console host, the in-process LAN server, voice) without libnx:
#
#   export PS4_SDK=<toolchains>/ps4-sdk
#   ps4/tools/prepare_jit_core.sh                     # once: ps4/melonDS-ps4 = melonDS 906e9eb + wp2 0001-0005 + ps4 0006..
#   ps4/tools/build_app.sh <toolchains> <build-root> test|live   # or by hand:
#   cmake -S ps4 -B <b> -DCMAKE_TOOLCHAIN_FILE=ps4/cmake/ps4_toolchain.cmake -DCMAKE_BUILD_TYPE=Release \
#         -DPS4_BUILD_APP=ON -DPS4_BUILD_PROBES=OFF -DPS4_BUILD_AUDIT=OFF -DPS4_SDL_PREFIX=<sdl> -DPS4_CHANNEL=test
#   cmake --build <b> --target blt2_app20_ps4     # -> <b>/blt2_app20_ps4.elf, packaged by ps4/tools/make_app_pkg.sh
#
# Rulings applied: 161 (3.5: the PS4 is equal to the other platforms, so the build carries voice, the in-process LAN server and
# the party code, not a join-only client); 24/134 (the JIT core of ps4/patches). PS4-7: the room identity comes from
# ps4_identity.cmake (core guard + ps4_room_class.cmake): the desktop static under policy lockstep while the PS4 core series is the
# pinned room-class member, else the PS4's own strict build identity (fail closed). No file added here is an input of the desktop
# identity. Nothing here edits a shared source, wp2/, switch20/ or the core.
#
# WHAT IS REAL AND WHAT IS A STUB (each stub names the job that replaces it; docs/v35/PS4-6.md has the same table):
#   real:  core (JIT), session, app, ui, ImGui core, zstd, wmnet, lansrv, voice (opus + speexdsp), the libc wraps, SDL 2.0.18 libs;
#   stub:  ps4/src/app_stubs.cpp (host seams the shared code asks the host for: none so far).
#   PS4-8: ps4/src/main_ps4.cpp is the main program (it replaced PS4-6's stub main), ps4/src/ps4_auto.cpp the TEST-only measurement.
# PS4-8: without the PS4 toolchain this file builds the HOST DESK CHECK of the same program (macOS, SDL2 of the host, the core
# with its desktop JIT): ps4/tools/host_auto.sh runs it as the desktop reference of the console's measurement. Not a product.
if(NOT PS4)
  set(PS4_HOST_CHECK ON)
  message(STATUS "[blt2][ps4] host desk check build (no PS4 toolchain): blt2_app20_ps4 for ${CMAKE_SYSTEM_NAME}")
  find_package(SDL2 REQUIRED)
  find_package(Git REQUIRED)
else()
  set(PS4_HOST_CHECK OFF)
endif()

# ---- options -------------------------------------------------------------------------------------------------------------
set(PS4_CHANNEL "test" CACHE STRING "release channel: test | live (compile definition BLT2_CHANNEL_LIVE; ps4/pkg/channels.txt)")
set_property(CACHE PS4_CHANNEL PROPERTY STRINGS test live)
if(NOT PS4_CHANNEL MATCHES "^(test|live)$")
  message(FATAL_ERROR "PS4_CHANNEL must be test or live (got '${PS4_CHANNEL}')")
endif()
set(PS4_CORE_DIR "${PS4_REPO}/ps4/melonDS-ps4" CACHE PATH "the PS4 core (ps4/tools/prepare_jit_core.sh): melonDS 906e9eb + wp2 patches + ps4 patches")
set(PS4_APP_MARCH "btver2" CACHE STRING "-march of the app and its core (btver2 = Jaguar, the PS4/Pro CPU; no FMA: float results do not change)")
option(PS4_APP_THINLTO "ThinLTO for the melonDS core (the measured fastest PS4 JIT row, docs/v31/w1_PS4JIT.md; OFF = plain -O3)" ON)
option(PS4_APP_VOICE "voice chat engine (opus + speexdsp; ruling 161: the PS4 is equal at 3.5)" ON)
# [3.5 PS4-10] hosting, the Switch's knobs (BLT2_SWITCH_LAN_HOST / BLT2_SWITCH_INET_HOST, ON there): the in-process LAN server
# (ps4/src/ps4_net_host.h) and the internet screen's "Oda Kur" (AppConfig::console_inet_host). OFF = joins only.
option(PS4_LAN_HOST "the PS4 hosts LAN rooms (in-process LAN server, app20/lansrv through host/switch/lan_host_switch)" ON)
option(PS4_INET_HOST "the PS4 may create internet rooms on the relay (AppConfig::console_inet_host)" ON)
set(PS4_FREEZE_LIST "" CACHE FILEPATH "the phase-5a freeze list (blt2-2.0/docs/evidence/phase5/build/identity_sources_sha256.txt, local only)")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ---- the channel table (ps4/pkg/channels.txt) --------------------------------------------------------------------------------
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/pkg/channels.txt" _ps4_chan_lines)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/pkg/channels.txt")
foreach(_l IN LISTS _ps4_chan_lines)
  if(_l MATCHES "^([A-Z_]+)=(.*)$")
    set(PS4_CH_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
  endif()
endforeach()
string(TOUPPER "${PS4_CHANNEL}" _ps4_chan_up)
set(PS4_TITLE_ID "${PS4_CH_${_ps4_chan_up}_TITLE_ID}")
set(PS4_TITLE "${PS4_CH_${_ps4_chan_up}_TITLE}")
set(PS4_DATA_DIR "${PS4_CH_${_ps4_chan_up}_DATA_DIR}")
if(NOT PS4_TITLE_ID OR NOT PS4_DATA_DIR OR NOT PS4_TITLE)
  message(FATAL_ERROR "ps4/pkg/channels.txt has no ${_ps4_chan_up}_TITLE_ID / _TITLE / _DATA_DIR")
endif()
message(STATUS "[blt2][ps4] app channel ${PS4_CHANNEL}: title id ${PS4_TITLE_ID}, title '${PS4_TITLE}', data folder ${PS4_DATA_DIR}")

set(PS4_APP_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/ps4_app_generated")
file(MAKE_DIRECTORY "${PS4_APP_GEN_DIR}")
file(WRITE "${PS4_APP_GEN_DIR}/ps4_channel.h.tmp"
"// Auto-generated by ps4/cmake/ps4_app.cmake from ps4/pkg/channels.txt -- do not edit.\n"
"#pragma once\n"
"#define BLT2_PS4_CHANNEL \"${PS4_CHANNEL}\"\n"
"#define BLT2_PS4_TITLE_ID \"${PS4_TITLE_ID}\"\n"
"#define BLT2_PS4_TITLE \"${PS4_TITLE}\"\n"
"#define BLT2_PS4_DATA_DIR \"${PS4_DATA_DIR}\"\n")
configure_file("${PS4_APP_GEN_DIR}/ps4_channel.h.tmp" "${PS4_APP_GEN_DIR}/ps4_channel.h" COPYONLY)

# ---- [CLEAN-TAK-1] the WM layers A/C, as app20/cmake/blt2_app.cmake: old (the derived files) | clean (wp2/net_src_clean) -------
# [CLEAN-TAK-2] the default is tools/pkg/wm_layer.sh's BLT2_WM_LAYER_DEFAULT (the one switch of packages, gates and developer
# trees; clean since 3.5, owner ruling 266); -DBLT2_WM_LAYER=old|clean always wins. A tree without that file defaults to clean.
set(_blt2_wm_default clean)
if(EXISTS "${PS4_REPO}/tools/pkg/wm_layer.sh")
  file(STRINGS "${PS4_REPO}/tools/pkg/wm_layer.sh" _blt2_wm_line REGEX "^BLT2_WM_LAYER_DEFAULT=(old|clean)$" LIMIT_COUNT 1)
  if(_blt2_wm_line)
    string(REGEX REPLACE "^BLT2_WM_LAYER_DEFAULT=" "" _blt2_wm_default "${_blt2_wm_line}")
  endif()
endif()
set(BLT2_WM_LAYER "${_blt2_wm_default}" CACHE STRING "WM layers A/C: old (the derived files, owner's Mac) | clean (wp2/net_src_clean)")
set_property(CACHE BLT2_WM_LAYER PROPERTY STRINGS old clean)
if(NOT BLT2_WM_LAYER MATCHES "^(old|clean)$")
  message(FATAL_ERROR "BLT2_WM_LAYER must be old or clean (got '${BLT2_WM_LAYER}')")
endif()
message(STATUS "[blt2][ps4] WM layers ${BLT2_WM_LAYER}")

# ---- the gates: NET_SRC_SHA256 + freeze list, then the core guard + the identity (PS4-7: room class) ----------------------
include(${CMAKE_CURRENT_LIST_DIR}/ps4_frozen_check.cmake)
set(PS4_ID_GEN_DIR "${PS4_APP_GEN_DIR}")
include(${CMAKE_CURRENT_LIST_DIR}/ps4_identity.cmake)

# ---- flags ---------------------------------------------------------------------------------------------------------------
# Jaguar code generation and the E10 flavour (-O3 -fno-semantic-interposition) for every target of the app; no machine path in
# the binaries (VS-7 style: the repository and the build directory are mapped out), so the same inputs give the same bytes
set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG")
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG")
if(NOT PS4_HOST_CHECK)
  add_compile_options(-march=${PS4_APP_MARCH})
endif()
add_compile_options(-fno-semantic-interposition
    "-ffile-prefix-map=${PS4_REPO}/=" "-ffile-prefix-map=${CMAKE_BINARY_DIR}/=build/")
find_package(Threads REQUIRED)
set(PS4_APP20 "${PS4_REPO}/app20")
set(PS4_WP2 "${PS4_REPO}/wp2")
set(PS4_NET "${PS4_WP2}/net_src")

# ---- libc shims of the toolchain (ps4/src/libc_*.c, ps4/include/ps4_compat.h) ----------------------------------------------
if(NOT PS4_HOST_CHECK)
add_library(ps4_libc_shims STATIC src/libc_once.c src/libc_sys.c src/libc_dns.c src/libc_env.c)
target_compile_options(ps4_libc_shims PRIVATE -w)
endif()
# every executable of the real app: the wraps (K5 pthread_once, entropy, sysconf, DNS), the older ps4_shims (clock ids,
# __cxa_thread_atexit_impl), the PT_TLS alignment anchor, and SceNet (musl's resolver / our resolver wrap)
function(ps4_use_libc_shims tgt)
  target_link_libraries(${tgt} PRIVATE ps4_libc_shims SceNet)
  target_link_options(${tgt} PRIVATE --wrap=pthread_once --wrap=getentropy --wrap=getrandom --wrap=sysconf
      --wrap=getaddrinfo --wrap=freeaddrinfo --wrap=gethostbyname
      --wrap=getenv --wrap=setenv --wrap=unsetenv --wrap=putenv)   # [3.7 X-KONSOL] libc_env.c
endfunction()
# the compatibility header, force-included into the shared code (no shared source is edited): socket constants
function(ps4_app_compat tgt)
  target_compile_options(${tgt} PRIVATE -include ${PS4_REPO}/ps4/include/ps4_compat.h)
endfunction()

# ---- melonDS core (PS4 JIT series), as the Switch / bench builds configure it ---------------------------------------------
set(BUILD_QT_SDL OFF CACHE BOOL "" FORCE)
set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
set(ENABLE_JIT ON CACHE BOOL "" FORCE)
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(ENABLE_GDBSTUB OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_LIBSLIRP OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO_RELEASE OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO OFF CACHE BOOL "" FORCE)
add_subdirectory("${PS4_CORE_DIR}" melonds-app EXCLUDE_FROM_ALL)
target_compile_options(core PRIVATE -w)
if(TARGET teakra)
  target_compile_options(teakra PRIVATE -w)
endif()
if(PS4_APP_THINLTO AND NOT PS4_HOST_CHECK)
  target_compile_options(core PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-flto=thin>)
endif()

# ---- zstd, ImGui core (+ the SDL2 and SDL_Renderer backends), ui, app --------------------------------------------------------
add_library(blt2_zstd STATIC "${PS4_APP20}/third_party/zstd/zstd.c")
target_include_directories(blt2_zstd PUBLIC "${PS4_APP20}/third_party/zstd")
target_compile_options(blt2_zstd PRIVATE -w)
target_link_libraries(blt2_zstd PRIVATE Threads::Threads)
get_target_property(_core_libs core INTERFACE_LINK_LIBRARIES)
if(_core_libs)
  list(REMOVE_ITEM _core_libs zstd)
  set_target_properties(core PROPERTIES INTERFACE_LINK_LIBRARIES "${_core_libs}")
endif()
target_link_libraries(core PUBLIC blt2_zstd)

set(PS4_IMGUI_DIR "${PS4_APP20}/third_party/imgui")
add_library(blt2_imgui STATIC "${PS4_IMGUI_DIR}/imgui.cpp" "${PS4_IMGUI_DIR}/imgui_draw.cpp" "${PS4_IMGUI_DIR}/imgui_tables.cpp"
    "${PS4_IMGUI_DIR}/imgui_widgets.cpp")
target_include_directories(blt2_imgui PUBLIC "${PS4_IMGUI_DIR}")
target_compile_definitions(blt2_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS
    IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_compile_options(blt2_imgui PRIVATE -w)
# the SDL_Renderer backend (the present path is decided by PS4-5; the SDL2 platform backend is needed either way)
add_library(blt2_imgui_sdl STATIC "${PS4_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp" "${PS4_IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp")
target_include_directories(blt2_imgui_sdl PUBLIC "${PS4_IMGUI_DIR}" "${PS4_IMGUI_DIR}/backends" "${PS4_SDL_PREFIX}/include/SDL2")
if(PS4_HOST_CHECK)
  target_link_libraries(blt2_imgui_sdl PUBLIC SDL2::SDL2)
endif()
target_compile_definitions(blt2_imgui_sdl PUBLIC _REENTRANT)
target_link_libraries(blt2_imgui_sdl PUBLIC blt2_imgui)
target_compile_options(blt2_imgui_sdl PRIVATE -w)

add_library(blt2_warnings INTERFACE)
target_compile_options(blt2_warnings INTERFACE -Wall -Wextra)

file(GLOB_RECURSE PS4_UI_SOURCES CONFIGURE_DEPENDS "${PS4_APP20}/ui/*.cpp")
list(SORT PS4_UI_SOURCES)
add_library(blt2_ui STATIC ${PS4_UI_SOURCES})
target_include_directories(blt2_ui PUBLIC "${PS4_APP20}")
target_link_libraries(blt2_ui PUBLIC blt2_imgui PRIVATE blt2_warnings)
# [3.5 SURUM-YAZI] the build number beside the version on the main screen (app20/cmake/blt2_build_stamp.cmake; the desktop's shared rule)
include("${PS4_APP20}/cmake/blt2_build_stamp.cmake")
blt2_build_stamp_setup(blt2_ui)
set_target_properties(blt2_ui PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

file(GLOB_RECURSE PS4_APP_SOURCES CONFIGURE_DEPENDS "${PS4_APP20}/app/*.cpp")
list(SORT PS4_APP_SOURCES)
# [SEY-8] the lobby's spectator lines (SEY-7), as app20/CMakeLists.txt (PS4-7: the eboot did not link since SEY-8 joined)
list(APPEND PS4_APP_SOURCES "${PS4_APP20}/spect/lobby_spect.cpp")
add_library(blt2_app STATIC ${PS4_APP_SOURCES})
target_include_directories(blt2_app PUBLIC "${PS4_APP20}")
target_compile_definitions(blt2_app PRIVATE BLT2_APP_WM_LAYER="${BLT2_WM_LAYER}")   # [CLEAN-TAK-2] R-3: the layer on Hakkında / Gelişmiş and in the log
# the public (v3) channel, as the Switch's TEST/live NROs: first-run Kurulum, own ROM and BIOS at fixed paths, generated firmware
target_compile_definitions(blt2_app PUBLIC BLT2_V3_SETUP=1)
if(PS4_CHANNEL STREQUAL "live")
  target_compile_definitions(blt2_app PUBLIC BLT2_CHANNEL_LIVE=1)
endif()
target_link_libraries(blt2_app PUBLIC Threads::Threads PRIVATE blt2_zstd blt2_warnings)
set_target_properties(blt2_app PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
ps4_app_compat(blt2_app)

# ---- voice (opus + speexdsp, the shared engine) -----------------------------------------------------------------------------
if(PS4_APP_VOICE)
  include("${PS4_APP20}/third_party/opus/opus_sources.cmake")
  include("${PS4_APP20}/third_party/speexdsp/speexdsp_sources.cmake")
  file(GLOB PS4_VOICE_SOURCES CONFIGURE_DEPENDS "${PS4_APP20}/voice/*.cpp")
  list(SORT PS4_VOICE_SOURCES)
  add_library(blt2_voice STATIC ${PS4_VOICE_SOURCES})
  target_include_directories(blt2_voice PUBLIC "${PS4_APP20}")
  target_link_libraries(blt2_voice PUBLIC blt2_app Threads::Threads PRIVATE blt2_opus blt2_speexdsp blt2_warnings)
  set_target_properties(blt2_voice PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
  ps4_app_compat(blt2_voice)
endif()

# ---- wmnet (the frozen B2W/2 codec and transport) -----------------------------------------------------------------------------
add_library(blt2_wmnet STATIC "${PS4_NET}/wm_net.cpp" "${PS4_NET}/wm_net_codec.cpp" "${PS4_NET}/wm_net_crypto.cpp"
    "${PS4_NET}/wm_net_impair.cpp" "${PS4_NET}/wm_net_link.cpp")
target_include_directories(blt2_wmnet PUBLIC "${PS4_NET}")
target_link_libraries(blt2_wmnet PUBLIC Threads::Threads)
set_target_properties(blt2_wmnet PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
ps4_app_compat(blt2_wmnet)

# ---- the session (real EngineSession + layer A/C) --------------------------------------------------------------------------
file(GLOB PS4_SESSION_SOURCES CONFIGURE_DEPENDS "${PS4_APP20}/session/*.cpp")
list(FILTER PS4_SESSION_SOURCES EXCLUDE REGEX "/session_stub\\.cpp$")
list(SORT PS4_SESSION_SOURCES)
set(_ps4_lc_replay "")
if(BLT2_WM_LAYER STREQUAL "clean")
  # [CLEAN-TAK-1] the clean layers (as app20/cmake/blt2_app.cmake): every top-level .cpp of wp2/net_src_clean; no derived file is
  # read; layer C's replay playback is its own (share_replay_begin)
  file(GLOB _ps4_wm_sources CONFIGURE_DEPENDS "${PS4_WP2}/net_src_clean/*.cpp")
  list(SORT _ps4_wm_sources)
  set(_ps4_lc_replay ON)
else()
  file(STRINGS "${PS4_NET}/wm_ds_hle.cpp" _ps4_lc_replay REGEX "nds_wm_ds_replay_begin")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PS4_NET}/wm_ds_hle.cpp")
  # wp2/net_src/wm_hle.cpp (frozen, Nintendo-derived) carries __DATE__ / __TIME__ in the code path of an unidentified build (line ~5070),
  # so its object holds the compile time whether or not that path runs: pin them for this file only, or two builds of the same inputs
  # would differ in the eboot (and so in the package). A compile option, the file is not edited.
  set_source_files_properties("${PS4_NET}/wm_hle.cpp" PROPERTIES
      COMPILE_OPTIONS "-Wno-builtin-macro-redefined;-D__DATE__=\"Jan-01-2026\";-D__TIME__=\"00:00:00\"")
  set(_ps4_wm_sources "${PS4_NET}/wm_hle.cpp" "${PS4_NET}/wm_ds_hle.cpp")
endif()
# [SEY-8] the spectator lane's SPLR v1 decoder (SEY-6), as app20/cmake/blt2_app.cmake (PS4-7: the eboot did not link without it)
add_library(blt2_session STATIC ${PS4_SESSION_SOURCES} ${_ps4_wm_sources} "${PS4_NET}/sha1.cpp"
    "${PS4_APP20}/spect/splr.cpp")
# shim first (the runner headers of layer A/C resolve to wp2/shim), the generated identity header last, as the Switch build
target_include_directories(blt2_session PUBLIC "${PS4_APP20}")
target_include_directories(blt2_session PRIVATE "${PS4_WP2}/shim" "${PS4_NET}" "${PS4_APP20}/session" "${PS4_ID_GEN_DIR}")
target_include_directories(blt2_session SYSTEM PRIVATE "${PS4_CORE_DIR}/src" "${PS4_SDL_PREFIX}/include/SDL2")
if(PS4_HOST_CHECK)
  target_link_libraries(blt2_session PUBLIC SDL2::SDL2)
endif()
target_compile_definitions(blt2_session PRIVATE BLT2_IDENTITY_SCOPE="R" BLT2_V3_SETUP=1 _REENTRANT)
if(BLT2_WM_LAYER STREQUAL "clean")
  target_compile_definitions(blt2_session PRIVATE BLT2_WM_LAYER_CLEAN=1)   # [CLEAN-TAK-1] app20/session/wm_layer.h
  target_include_directories(blt2_session PRIVATE "${PS4_WP2}/net_src_clean")
endif()
if(PS4_ROOM_MEMBER)
  # PS4-7 (ps4_room_class.cmake): the desktop's lockstep policy, so session/net_identity.cpp prints the class token for the PS4's
  # x64 JIT with fastmem off (kLockstepClass) and rooms run the JIT (ruling 38), as the Switch B2 build; not a member: strict
  target_compile_definitions(blt2_session PRIVATE BLT2_ENGINE_POLICY_LOCKSTEP=1)
endif()
if(PS4_CHANNEL STREQUAL "live")
  target_compile_definitions(blt2_session PRIVATE BLT2_CHANNEL_LIVE=1)
endif()
if(_ps4_lc_replay)
  target_compile_definitions(blt2_session PRIVATE BLT2_LAYERC_REPLAY=1)
  message(STATUS "[blt2][ps4] layer C carries the replay hook (R1): replay playback compiled in (the PS4 v1 keeps it off at run time)")
endif()
target_link_libraries(blt2_session PUBLIC core blt2_wmnet)
set_target_properties(blt2_session PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
ps4_app_compat(blt2_session)

# ---- the in-process LAN server (ruling 161: the PS4 hosts too) --------------------------------------------------------------
file(GLOB PS4_LANSRV_SOURCES CONFIGURE_DEPENDS "${PS4_APP20}/lansrv/src/*.cpp")
list(FILTER PS4_LANSRV_SOURCES EXCLUDE REGEX "/main_lansrv\\.cpp$")
list(SORT PS4_LANSRV_SOURCES)
add_library(blt2_lansrv STATIC ${PS4_LANSRV_SOURCES})
if(NOT PS4_APP_VOICE)
  target_sources(blt2_lansrv PRIVATE "${PS4_APP20}/voice/wire.cpp" "${PS4_APP20}/voice/crypto.cpp")
endif()
target_include_directories(blt2_lansrv PUBLIC "${PS4_APP20}/lansrv/src" "${PS4_APP20}")
# floating point as lansrv's own build: the automatic-L replay compares IEEE bits with the Rust crate (no contraction)
target_compile_options(blt2_lansrv PRIVATE -ffp-contract=off -fno-fast-math -Wno-unused-parameter)
set_target_properties(blt2_lansrv PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(blt2_lansrv PUBLIC blt2_wmnet blt2_app Threads::Threads PRIVATE blt2_warnings)
if(PS4_APP_VOICE)
  target_link_libraries(blt2_lansrv PUBLIC blt2_voice)
endif()
ps4_app_compat(blt2_lansrv)

# ---- the executable ---------------------------------------------------------------------------------------------------------
# PS4-8: the real main program (main_ps4.cpp: AppMachine + UI + session in one loop, the GL path of PS4-5), the TEST-only
# unattended measurement (ps4_auto.cpp) and the Kurulum path map (path_map.c, the --wrap list of ps4_use_path_map below)
if(PS4_HOST_CHECK)
  add_executable(blt2_app20_ps4 src/main_ps4.cpp src/ps4_auto.cpp src/app_stubs.cpp)   # no path map (host_auto.sh links the files)
  # [3.5 PS4-10] the desk twin's automation port for the room gates (ps4_desk_port.h; the desktop's transport, never in the eboot)
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_desk_port.cpp "${PS4_APP20}/host/desktop/debug_port.cpp")
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_ime.cpp "${PS4_APP20}/host/switch/swkbd_bridge.cpp")   # [3.5 PS4-KLAVYE]
  # [3.5 PS4-9] the crash log and the Switch's stylus (no libnx in either); ps4_safe_io.cpp is the console's rename wrap (not linked here)
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_crash.cpp "${PS4_APP20}/host/switch/docked_stylus.cpp")
else()
  # ps4_threads.c (round 2): the libc++ timed-wait errno fix (the 0102 abort) and thread names, --wrap list below
  add_executable(blt2_app20_ps4 src/main_ps4.cpp src/ps4_auto.cpp src/path_map.c src/ps4_threads.c src/app_stubs.cpp)
  # [3.5 PS4-COKME-1] locks for musl's stdio (unlocked on the console: the 03.58 SIGBUS in vfprintf), --wrap list below
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_stdio_lock.c)
  # [3.5 PS4-KLAVYE] the system keyboard (libSceImeDialog by name) and the Switch's ImGui bridge for its result
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_ime.cpp "${PS4_APP20}/host/switch/swkbd_bridge.cpp")
  # [3.5 PS4-9] the crash log, the flush-before-rename + write timing (path_map.c calls it from the rename wrap), the Switch's stylus
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_crash.cpp src/ps4_safe_io.cpp "${PS4_APP20}/host/switch/docked_stylus.cpp")
endif()
# [3.5 PS4-10] rooms: who may host (ps4_net_host.h) and the Switch's in-process LAN server object (portable: POSIX sockets, a pthread)
target_sources(blt2_app20_ps4 PRIVATE src/ps4_net_host.cpp "${PS4_APP20}/host/switch/lan_host_switch.cpp")
# [3.7 Y-PS4IZLE] watching, the return, "Katıl" into a running match and the server's recordings: the spectator link through the Switch's
# backlog guard (host/switch/spect_switch.*: portable, no libnx); not an identity input (host/switch is outside the desktop scope)
target_sources(blt2_app20_ps4 PRIVATE "${PS4_APP20}/host/switch/spect_switch.cpp")
# [3.7 P-ANALIZ] «Analiz» of a replay: the desktop's headless job (portable: a pthread and the session seam; host/common/analysis_runner.h)
target_sources(blt2_app20_ps4 PRIVATE "${PS4_APP20}/host/desktop/analysis_job.cpp")
# [3.7 Y-PS4FILTRE2] the display filters (docs/v37/Y-PS4FILTRE2.md): the CPU pipeline (ps4/src/ps4_filter.*) over the port's own CPU
# xBRZ / HQx (app20/present/xbrz.cpp, hqx.cpp, unchanged), the shared 59.5 FPS rule and offer (present/filter_guard.cpp, filter_offer.cpp)
# and the Switch's honest-check pieces (host/switch/filter_check.cpp + sw2d_perf.cpp: portable, no libnx). None is an identity input
# (app20/present and host/switch are outside the desktop scope; the PS4 presents the desktop room identity while a class member)
target_sources(blt2_app20_ps4 PRIVATE src/ps4_filter.cpp "${PS4_APP20}/present/xbrz.cpp" "${PS4_APP20}/present/hqx.cpp"
    "${PS4_APP20}/present/filter_guard.cpp" "${PS4_APP20}/present/filter_offer.cpp"
    "${PS4_APP20}/host/switch/filter_check.cpp" "${PS4_APP20}/host/switch/sw2d_perf.cpp")
# [3.7 Y-PS4GPU2] the GPU path (ps4/src/ps4_gpu_filter.*): the app's own filter passes as the checked-in PS4 GPU programs of
# ps4/probes/gpufilter/gen (tools/gen_shaders.py; ps4/tools/build_app.sh stops on a stale set), loaded through Piglet at start
target_sources(blt2_app20_ps4 PRIVATE src/ps4_gpu_filter.cpp)
target_include_directories(blt2_app20_ps4 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/probes/gpufilter")
target_compile_definitions(blt2_app20_ps4 PRIVATE BLT2_PS4_LAN_HOST=$<BOOL:${PS4_LAN_HOST}> BLT2_PS4_INET_HOST=$<BOOL:${PS4_INET_HOST}>)
# [3.5 PS4-11] voice chat: the Switch's voice host (host/switch/voice_host_switch.*, the capture and output owners, the PCM conversion, the
# per-frame rules, the button roles) is compiled UNCHANGED into the program; ps4/src/ps4_voice_nx.cpp is its device and thread layer
# (voice_nx.h) over ps4_voice_dev.* (sceAudioIn / sceAudioOut taken by name at run time: NO new import). Nothing under app20/ changed.
if(PS4_APP_VOICE)
  target_sources(blt2_app20_ps4 PRIVATE src/ps4_voice_dev.cpp src/ps4_voice_nx.cpp
      "${PS4_APP20}/host/switch/voice_host_switch.cpp" "${PS4_APP20}/host/switch/voice_capture_owner.cpp"
      "${PS4_APP20}/host/switch/voice_out_owner.cpp" "${PS4_APP20}/host/switch/voice_pcm.cpp"
      "${PS4_APP20}/host/switch/voice_switch_core.cpp" "${PS4_APP20}/host/switch/switch_buttons.cpp")
  if(PS4_HOST_CHECK)   # the desk twin: a fake sceAudioIn / sceAudioOut under the real adapters (never in the eboot)
    target_sources(blt2_app20_ps4 PRIVATE src/ps4_voice_fake.cpp)
  endif()
endif()
target_compile_definitions(blt2_app20_ps4 PRIVATE BLT2_SWITCH_VOICE_IN_APP=$<BOOL:${PS4_APP_VOICE}>)
message(STATUS "[blt2][ps4] voice chat (PS4-11): PS4_APP_VOICE=${PS4_APP_VOICE}")
message(STATUS "[blt2][ps4] rooms (PS4-10): PS4_LAN_HOST=${PS4_LAN_HOST} PS4_INET_HOST=${PS4_INET_HOST}")
set_target_properties(blt2_app20_ps4 PROPERTIES SUFFIX ".elf" CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
target_include_directories(blt2_app20_ps4 PRIVATE "${PS4_APP20}" "${PS4_ID_GEN_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${PS4_IMGUI_DIR}/backends" "${PS4_SDL_PREFIX}/include/SDL2")
target_include_directories(blt2_app20_ps4 SYSTEM PRIVATE "${PS4_CORE_DIR}/src")
target_compile_definitions(blt2_app20_ps4 PRIVATE _REENTRANT)
if(NOT PS4_HOST_CHECK)
  target_link_options(blt2_app20_ps4 PRIVATE --wrap=open --wrap=stat --wrap=lstat --wrap=mkdir --wrap=rename --wrap=unlink
      --wrap=rmdir --wrap=truncate --wrap=chdir --wrap=pthread_cond_timedwait --wrap=pthread_create
      # round 4: musl's 4-byte pthread_mutexattr_t vs libkernel's 8-byte pointer (ps4_threads.c; the 0104 capture thread)
      --wrap=pthread_mutexattr_init --wrap=pthread_mutexattr_settype --wrap=pthread_mutexattr_destroy --wrap=pthread_mutex_init
      # [3.5 PS4-COKME-1] ps4_stdio_lock.c: every stdio call that writes, flushes, opens, closes or re-buffers a FILE takes a lock
      # (only names the program references: a wrap of an unused name would pull Sony's libc function in as a NEW import,
      # e.g. freopen / perror / putc, which libc.a does not give this link)
      --wrap=vfprintf --wrap=fprintf --wrap=vprintf --wrap=printf --wrap=fputs --wrap=puts --wrap=fputc --wrap=putchar
      --wrap=fwrite --wrap=fflush --wrap=fputwc --wrap=vfwprintf --wrap=fopen --wrap=fdopen --wrap=fclose --wrap=setvbuf)
endif()
target_compile_definitions(blt2_app20_ps4 PRIVATE BLT2_V3_SETUP=1)
# [3.7 P-YEREL-PARTI] the Party match's server recording (app20/lansrv/src/party_rec.h, in blt2_lansrv; glue in host/common/app_config_fill.h)
target_compile_definitions(blt2_app20_ps4 PRIVATE BLT2_PARTY_REC=1)
if(PS4_CHANNEL STREQUAL "live")
  target_compile_definitions(blt2_app20_ps4 PRIVATE BLT2_CHANNEL_LIVE=1)
endif()
ps4_app_compat(blt2_app20_ps4)
# --whole-archive on OUR libraries (PS4-6): EVERY object of the real app links, so any symbol the host must provide shows up as
# an undefined reference (docs/v35/PS4-6.md); kept with the real main (PS4-8) so the eboot carries the whole app
set(_ps4_whole blt2_ui blt2_app blt2_session blt2_wmnet blt2_lansrv)
if(PS4_APP_VOICE)
  list(APPEND _ps4_whole blt2_voice)
endif()
if(PS4_HOST_CHECK)
  target_link_libraries(blt2_app20_ps4 PRIVATE ${_ps4_whole} core blt2_imgui_sdl blt2_warnings SDL2::SDL2)
  # [3.5 PS4-10] the room services' host test (ps4/tests/net_host_test.cpp: knobs with a fake environment, the in-process LAN
  # server object as the PS4 makes it); run by ps4/tools/host_tests.sh <out> <host build dir> <port>
  add_executable(ps4_net_host_test tests/net_host_test.cpp src/ps4_net_host.cpp "${PS4_APP20}/host/switch/lan_host_switch.cpp")
  target_include_directories(ps4_net_host_test PRIVATE "${PS4_APP20}" "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(ps4_net_host_test PRIVATE blt2_lansrv blt2_app Threads::Threads blt2_warnings)
  set_target_properties(ps4_net_host_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  return()
endif()
# [3.5 PS4-10] the socket constants of the shared network code against FreeBSD's (compile-time only, nothing is linked from it)
add_library(ps4_net_consts_check OBJECT tests/net_consts_check.cpp)
set_target_properties(ps4_net_consts_check PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
ps4_app_compat(ps4_net_consts_check)
add_dependencies(blt2_app20_ps4 ps4_net_consts_check)
target_link_libraries(blt2_app20_ps4 PRIVATE --whole-archive ${_ps4_whole} --no-whole-archive)
target_link_libraries(blt2_app20_ps4 PRIVATE core blt2_imgui_sdl blt2_warnings)
# c++ first: the unwinder from libc++.a (PS4-1b); then the same system libraries as the SDL probe plus the network ones
target_link_libraries(blt2_app20_ps4 PRIVATE c++ ${PS4_SDL_PREFIX}/lib/libSDL2.a pthread m SceSystemService SceSysUtil SceSysmodule
    SceUserService SceAudioOut ScePad ScePigletv2VSH SceVideoOut SceNetCtl)
ps4_use_libc_shims(blt2_app20_ps4)
ps4_use_clock_shim(blt2_app20_ps4)
ps4_use_tls_align(blt2_app20_ps4)
if(PS4_APP_THINLTO)
  target_link_options(blt2_app20_ps4 PRIVATE --lto-O3)
endif()
add_custom_command(TARGET blt2_app20_ps4 POST_BUILD
    COMMAND python3 -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_elf.py" "$<TARGET_FILE:blt2_app20_ps4>"
    COMMENT "PS4 ELF checks (PT_TLS align >= 32)" VERBATIM)
