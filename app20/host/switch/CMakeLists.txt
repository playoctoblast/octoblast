# app20/host/switch/CMakeLists.txt -- Full Nintendo Switch application build (GÖREV 06, Phase A; G06 fix round).
#
# Configure and build (from repo root):
#   cmake -S app20/host/switch -B build-app20-switch-a \
#     -DCMAKE_TOOLCHAIN_FILE=app20/cmake/switch.cmake -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-app20-switch-a -j4
#
# SW-2D S2 on the Switch (docs/SW2D_S2_SWITCH.md): -DBLT2_RENDERER=gl builds the GL NRO (blt2_app20_switch_gl.nro) from
# switch20/melonDS-sw-gl (switch20/tools/prepare_core.sh --gl); the default soft build is the SDL_Renderer NRO as before.
# -DBLT2_SWITCH_SESSION_STUB=ON links the stub session instead of the real one: a cloud link check of the host
# (blt2_app20_switch_stub_<renderer>.nro), never for the console.
cmake_minimum_required(VERSION 3.16)

if(DEFINED CMAKE_TOOLCHAIN_FILE AND NOT IS_ABSOLUTE "${CMAKE_TOOLCHAIN_FILE}" AND NOT EXISTS "${CMAKE_BINARY_DIR}/${CMAKE_TOOLCHAIN_FILE}")
  if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../../${CMAKE_TOOLCHAIN_FILE}")
    get_filename_component(_abs_tc "${CMAKE_CURRENT_LIST_DIR}/../../../${CMAKE_TOOLCHAIN_FILE}" ABSOLUTE)
    set(CMAKE_TOOLCHAIN_FILE "${_abs_tc}" CACHE FILEPATH "Switch toolchain" FORCE)
  endif()
elseif(NOT NINTENDO_SWITCH AND NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_LIST_DIR}/../../cmake/switch.cmake" CACHE FILEPATH "Switch toolchain" FORCE)
endif()

project(blt2_app20_switch LANGUAGES C CXX ASM)

include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/switch.cmake")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

get_filename_component(BLT2_APP20_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
get_filename_component(BLT2_REPO_ROOT "${BLT2_APP20_DIR}/.." ABSOLUTE)
set(BLT2_IMGUI_DIR "${BLT2_APP20_DIR}/third_party/imgui")

add_library(blt2_warnings INTERFACE)
target_compile_options(blt2_warnings INTERFACE -Wall -Wextra)

find_package(Threads REQUIRED)
find_package(SDL2 CONFIG REQUIRED)

# --- SW-2D S2: the renderer of the DS screens (app20/CMakeLists.txt BLT2_RENDERER; default soft until S5) ---
# soft = the melonDS software renderer, CPU pixels into SDL_Renderer textures (phase A, unchanged). gl = the GL 2D
# renderer (wp2/patches-gl) + soft 3D on switch20/melonDS-sw-gl; one SDL OpenGL window and context (desktop GL 3.3 core,
# else OpenGL ES 3.2: host/switch/switch_gl.*), the shared DS presenter host/desktop/gl_present.* and
# imgui_impl_opengl3. A soft and a gl console refuse each other (renderer=gl in the identity, docs/SW2D_DESIGN.md 1).
set(BLT2_RENDERER "soft" CACHE STRING "DS screen renderer: soft | gl")
set_property(CACHE BLT2_RENDERER PROPERTY STRINGS soft gl)
if(NOT BLT2_RENDERER MATCHES "^(soft|gl)$")
  message(FATAL_ERROR "BLT2_RENDERER must be soft or gl (got '${BLT2_RENDERER}')")
endif()
option(BLT2_SWITCH_SESSION_STUB "Link session/session_stub.cpp instead of the real session (cloud link check only)" OFF)
message(STATUS "[blt2][switch] DS renderer ${BLT2_RENDERER}")
if(BLT2_SWITCH_SESSION_STUB)
  message(STATUS "[blt2][switch] BLT2_SWITCH_SESSION_STUB=ON: stub session, no emulator (a link check; never stage this NRO)")
endif()

# BLT2_WM_LAYER (research/cleanroom-net; design notes, not public), as app20/cmake/blt2_app.cmake: "old" (until 3.5 the
# default) = the layers in wp2/net_src that the project records as derived (owner's Mac only); "clean" = the clean
# layers of wp2/net_src_clean (an empty skeleton until P2-2 / P2-3), built WITHOUT the derived files (neither compiled
# nor hashed, even where they exist). switch_identity.cmake and switch_room_class.cmake follow the same choice.
# [CLEAN-TAK-2] the default is tools/pkg/wm_layer.sh's BLT2_WM_LAYER_DEFAULT (the one switch of packages, gates and developer
# trees; clean since 3.5, owner ruling 266); -DBLT2_WM_LAYER=old|clean always wins. A tree without that file defaults to clean.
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
message(STATUS "[blt2][switch] WM layers ${BLT2_WM_LAYER}")

# Verify Switch melonDS-sw core patch stack and generate blt2_static_identity.h.
set(BLT2_SW_REPO_ROOT  "${BLT2_REPO_ROOT}")
set(BLT2_SW_CORE_DIR   "${BLT2_REPO_ROOT}/switch20/melonDS-sw")
set(BLT2_SW_GL OFF)
if(BLT2_RENDERER STREQUAL "gl")
  set(BLT2_SW_CORE_DIR "${BLT2_REPO_ROOT}/switch20/melonDS-sw-gl")
  set(BLT2_SW_GL ON)
endif()
set(BLT2_SW_ID_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
include("${CMAKE_CURRENT_LIST_DIR}/switch_identity.cmake")

# --- Vendored zstd v1.5.7 (used by app/replay/* and melonDS core) ---
add_library(blt2_zstd STATIC "${BLT2_APP20_DIR}/third_party/zstd/zstd.c")
target_include_directories(blt2_zstd PUBLIC "${BLT2_APP20_DIR}/third_party/zstd")
target_compile_options(blt2_zstd PRIVATE -w)
target_link_libraries(blt2_zstd PRIVATE Threads::Threads)

# --- compile flavour (G06 fix F9) ---
# "o3" = the E10 flavour the console measured: -O3 -fno-semantic-interposition (switch20/tools/build_perf3.sh,
# docs/E10_PERF.md: the devkitA64 toolchain compiles with -fPIC, which otherwise stops GCC from inlining non-inline
# functions within a file). r06 (clk1785, handheld, docs/evidence/e10/console2/clk1785) held 59.9 FPS with it; the bench
# emu mean was 10.33 ms (O3) vs 11.40 ms (O2). "o2" = devkitPro's stock Release flags. Like E10, the flavour applies to
# every target of this build (core, session, app, ui, ImGui); set before any target and before the core's subdirectory.
set(BLT2_SWITCH_FLAVOUR "o3" CACHE STRING "Switch compile flavour: o3 (E10 r06) | o2 (devkitPro stock)")
set_property(CACHE BLT2_SWITCH_FLAVOUR PROPERTY STRINGS o3 o2)
if(BLT2_SWITCH_FLAVOUR STREQUAL "o3")
  set(_blt2_sw_release_flags "-g -O3 -DNDEBUG -fno-semantic-interposition")
elseif(BLT2_SWITCH_FLAVOUR STREQUAL "o2")
  set(_blt2_sw_release_flags "-g -O2 -DNDEBUG")
else()
  message(FATAL_ERROR "BLT2_SWITCH_FLAVOUR must be o3 or o2 (got '${BLT2_SWITCH_FLAVOUR}')")
endif()
set(CMAKE_C_FLAGS_RELEASE   "${_blt2_sw_release_flags}")
set(CMAKE_CXX_FLAGS_RELEASE "${_blt2_sw_release_flags}")
message(STATUS "[blt2][switch] compile flavour ${BLT2_SWITCH_FLAVOUR}: ${_blt2_sw_release_flags} (build type ${CMAKE_BUILD_TYPE})")

# --- Switch melonDS core (switch20/melonDS-sw) ---
set(BUILD_QT_SDL         OFF CACHE BOOL "" FORCE)
if(BLT2_SW_GL)
  set(ENABLE_OGLRENDERER ON  CACHE BOOL "" FORCE)
  # as app20/cmake/blt2_app.cmake: every target that includes a core GL header needs the same definition
  add_compile_definitions(MELONDS_GL_HEADER=\"frontend/glad/glad.h\")
else()
  set(ENABLE_OGLRENDERER OFF CACHE BOOL "" FORCE)
endif()
set(ENABLE_JIT           ON  CACHE BOOL "" FORCE)
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(ENABLE_GDBSTUB       OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_LIBSLIRP  OFF CACHE BOOL "" FORCE)
# G06 fix F6: no LTO, as switch20/CMakeLists.txt. melonDS defaults ENABLE_LTO_RELEASE to ON on a fresh cache only, so a
# first configure built an LTO core and a re-configure did not (two different NROs from one commit).
set(ENABLE_LTO_RELEASE   OFF CACHE BOOL "" FORCE)
set(ENABLE_LTO           OFF CACHE BOOL "" FORCE)

add_subdirectory("${BLT2_SW_CORE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/melonDS-sw" EXCLUDE_FROM_ALL)
target_compile_options(core PRIVATE -w)
if(TARGET teakra)
  target_compile_options(teakra PRIVATE -w)
endif()

get_target_property(_core_libs core INTERFACE_LINK_LIBRARIES)
if(_core_libs)
  list(REMOVE_ITEM _core_libs zstd)
  set_target_properties(core PROPERTIES INTERFACE_LINK_LIBRARIES "${_core_libs}")
endif()
target_link_libraries(core PUBLIC blt2_zstd)

# --- Dear ImGui v1.92.9b core (no backends, no SDL/libnx) ---
add_library(blt2_imgui STATIC
  "${BLT2_IMGUI_DIR}/imgui.cpp"
  "${BLT2_IMGUI_DIR}/imgui_draw.cpp"
  "${BLT2_IMGUI_DIR}/imgui_tables.cpp"
  "${BLT2_IMGUI_DIR}/imgui_widgets.cpp")
target_include_directories(blt2_imgui PUBLIC "${BLT2_IMGUI_DIR}")
target_compile_definitions(blt2_imgui PUBLIC
  IMGUI_DISABLE_DEMO_WINDOWS
  IMGUI_DISABLE_DEBUG_TOOLS
  IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_compile_options(blt2_imgui PRIVATE -w)

# SW-2D S2: the core tree's glad (GL loader of the core, the host and imgui_impl_opengl3). devkitA64 has no dlfcn.h:
# compat/dlfcn.h lets glad.c compile unchanged (gladLoadGL, the only dlopen user, is never called). [v3-upscale] soft
# builds compile it too: the display filters' GL present mode (main_switch.cpp, docs/V3_UPSCALE.md).
add_library(blt2_sw_glad STATIC "${BLT2_SW_CORE_DIR}/src/frontend/glad/glad.c")
target_include_directories(blt2_sw_glad PUBLIC "${BLT2_SW_CORE_DIR}/src")
target_include_directories(blt2_sw_glad PRIVATE "${CMAKE_CURRENT_LIST_DIR}/compat")
target_compile_options(blt2_sw_glad PRIVATE -w)
if(BLT2_SW_GL)

  # imgui_impl_opengl3, build flags only (the vendored file is unchanged): its embedded loader needs dlopen, so it
  # takes the core's glad as a custom loader; one build serves desktop GL and ES contexts (the profile is read at run
  # time; host/switch/switch_gl.cpp passes the matching GLSL version)
  add_library(blt2_imgui_sdl STATIC
    "${BLT2_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
    "${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp")
  target_compile_definitions(blt2_imgui_sdl PRIVATE IMGUI_IMPL_OPENGL_LOADER_CUSTOM)
  set_source_files_properties("${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp" PROPERTIES
    COMPILE_OPTIONS "-include;frontend/glad/glad.h")
  target_link_libraries(blt2_imgui_sdl PUBLIC blt2_sw_glad)
  target_compile_definitions(blt2_imgui_sdl PUBLIC BLT2_RENDERER_GL=1)
else()
  # [v3-upscale] the SDL_Renderer backend (Standart) and the GL one (the display filters' GL present mode), the latter
  # over the core's glad as in gl builds
  add_library(blt2_imgui_sdl STATIC
    "${BLT2_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
    "${BLT2_IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp"
    "${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp")
  target_compile_definitions(blt2_imgui_sdl PRIVATE IMGUI_IMPL_OPENGL_LOADER_CUSTOM)
  set_source_files_properties("${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp" PROPERTIES
    COMPILE_OPTIONS "-include;frontend/glad/glad.h")
  target_link_libraries(blt2_imgui_sdl PUBLIC blt2_sw_glad)
  target_compile_definitions(blt2_imgui_sdl PUBLIC BLT2_PRESENT_GL=1)
endif()
target_include_directories(blt2_imgui_sdl PUBLIC "${BLT2_IMGUI_DIR}" "${BLT2_IMGUI_DIR}/backends")
target_link_libraries(blt2_imgui_sdl PUBLIC blt2_imgui SDL2::SDL2)
target_compile_options(blt2_imgui_sdl PRIVATE -w)

# --- blt2_ui: ui/** + ImGui core (layer rule: no SDL/libnx headers exposed here) ---
file(GLOB_RECURSE BLT2_UI_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/ui/*.cpp")
list(SORT BLT2_UI_SOURCES)
add_library(blt2_ui STATIC ${BLT2_UI_SOURCES})
target_include_directories(blt2_ui PUBLIC "${BLT2_APP20_DIR}")
target_link_libraries(blt2_ui PUBLIC blt2_imgui PRIVATE blt2_warnings)
# [3.5 SURUM-YAZI] the build number beside the version on the main screen (app20/cmake/blt2_build_stamp.cmake; the desktop's shared rule)
include("${BLT2_APP20_DIR}/cmake/blt2_build_stamp.cmake")
blt2_build_stamp_setup(blt2_ui)

# --- blt2_app: app/** portable sources ---
file(GLOB_RECURSE BLT2_APP_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/app/*.cpp")
list(SORT BLT2_APP_SOURCES)
list(APPEND BLT2_APP_SOURCES "${BLT2_APP20_DIR}/spect/lobby_spect.cpp")   # [SEY-8] as app20/CMakeLists.txt (CORE-35: the NRO did not link)
add_library(blt2_app STATIC ${BLT2_APP_SOURCES})
target_include_directories(blt2_app PUBLIC "${BLT2_APP20_DIR}")
target_compile_definitions(blt2_app PRIVATE BLT2_APP_WM_LAYER="${BLT2_WM_LAYER}")   # [CLEAN-TAK-2] R-3: the layer on Hakkında / Gelişmiş and in the log
# [v3-pub] the public (v3) channel's first-run Kurulum (app_api.h 7c): PUBLIC, so every user of app_api.h sees one AppConfig
option(BLT2_V3_SETUP "v3 public channel: first-run Kurulum (own ROM at a fixed SD path; built-in FreeBIOS, generated firmware)" OFF)
if(BLT2_V3_SETUP)
  target_compile_definitions(blt2_app PUBLIC BLT2_V3_SETUP=1)
  # [v3 polish 1] the public name in hbmenu (PLAN 8.1 ruling 61 (2)); a normal variable, so it wins over the cached 2.x title
  # of cmake/switch.cmake (-DBLT2_SWITCH_NACP_TITLE still names a 2.x build)
  set(BLT2_SWITCH_NACP_TITLE "Octoblast")
  set(BLT2_SWITCH_NACP_AUTHOR "Unofficial fan project")
  # [v3 r-host] version 3.0 (ruling 78) and the owner's 3.0 icon in hbmenu (ruling 80; tools/pkg/make_icons.sh)
  set(BLT2_SWITCH_NACP_VERSION "3.7")   # [VERS-37] 3.7
  set(BLT2_SWITCH_NRO_ICON "${BLT2_APP20_DIR}/assets/icon/octoblast_switch_256.jpg")
endif()
message(STATUS "app20 switch: v3 Kurulum ${BLT2_V3_SETUP}")
# [v3 pkg] the release channel, as the desktop's (app20/CMakeLists.txt BLT2_CHANNEL, app_api.h): test (the default and
# what every Switch build compiled so far: TEST names, lobby port 26790 for a bare IP and for LAN discovery) | live (the
# live names and lobby port 26700). A compile definition only, PUBLIC like BLT2_V3_SETUP: no hashed file differs, so
# both channels present the same room identity (docs/V3_PKG.md, finding PKG-2)
set(BLT2_CHANNEL "test" CACHE STRING "release channel: test | live")
set_property(CACHE BLT2_CHANNEL PROPERTY STRINGS test live)
if(NOT BLT2_CHANNEL MATCHES "^(test|live)$")
  message(FATAL_ERROR "BLT2_CHANNEL must be test or live (got '${BLT2_CHANNEL}')")
endif()
if(BLT2_CHANNEL STREQUAL "live")
  target_compile_definitions(blt2_app PUBLIC BLT2_CHANNEL_LIVE=1)
elseif(BLT2_V3_SETUP)
  # [v3 r-host] ruling 85: the TEST NRO lives in its own folder (sdmc:/switch/octoblast_test/, main_switch.cpp) and is named
  # "Octoblast TEST" in hbmenu, as the TEST apps on Mac and Windows, so it is never mistaken for the friends' NRO
  # [H-DERLEME-KUCUK SW-NRO-AD] a measurement or comparison NRO (a clean-build run, an old build kept for A/B) may carry a
  # suffix so hbmenu lists it under its own name instead of a second "Octoblast TEST": -DBLT2_SWITCH_NACP_TITLE_SUFFIX=" clean".
  # Empty (the default) = the title above, byte for byte as before. Never for a package: package_v3.sh refuses a suffix.
  set(BLT2_SWITCH_NACP_TITLE_SUFFIX "" CACHE STRING "text appended to the TEST NRO's hbmenu title (measurement builds only)")
  set(BLT2_SWITCH_NACP_TITLE "Octoblast TEST${BLT2_SWITCH_NACP_TITLE_SUFFIX}")
endif()
message(STATUS "app20 switch: release channel ${BLT2_CHANNEL}")
target_link_libraries(blt2_app PUBLIC Threads::Threads PRIVATE blt2_zstd blt2_warnings)

# --- [v3-switch-voice] voice chat on the Switch (PLAN 8.1 ruling 71; docs/V3_SWITCH_VOICE.md) ---
# BLT2_SWITCH_VOICE: auto (the default) = BLT2_V3_SETUP, so a 2.x Switch build of this line links no Opus and shows nothing
# (the desktop's VI-6 rule); ON / OFF force it. With it: blt2_opus (libopus 1.6.1) and blt2_speexdsp (SpeexDSP 1.2.1: echo
# cancellation, noise suppression, AGC), both vendored with the build path mapped out (VS-7), and blt2_voice (voice/: the
# shared engine) in this build's compile flavour; the host's voice files below (host/switch/voice_*.cpp, audin_client.c).
# voice/, third_party/ and host/switch/ are not room identity inputs (switch_room_class.cmake), so the room identity does
# not depend on this option. The NRO token "novoice" turns the engine off at run time (AppConfig::voice_available false).
set(BLT2_SWITCH_VOICE "auto" CACHE STRING "voice chat on the Switch: auto (= BLT2_V3_SETUP) | ON | OFF")
set_property(CACHE BLT2_SWITCH_VOICE PROPERTY STRINGS auto ON OFF)
if(BLT2_SWITCH_VOICE STREQUAL "auto")
  set(BLT2_SWITCH_VOICE_IN_APP ${BLT2_V3_SETUP})
elseif(BLT2_SWITCH_VOICE)
  set(BLT2_SWITCH_VOICE_IN_APP ON)
else()
  set(BLT2_SWITCH_VOICE_IN_APP OFF)
endif()
message(STATUS "app20 switch: voice chat ${BLT2_SWITCH_VOICE_IN_APP} (BLT2_SWITCH_VOICE=${BLT2_SWITCH_VOICE})")
if(BLT2_SWITCH_VOICE_IN_APP)
  include("${BLT2_APP20_DIR}/third_party/opus/opus_sources.cmake")
  include("${BLT2_APP20_DIR}/third_party/speexdsp/speexdsp_sources.cmake")
  file(GLOB BLT2_SW_VOICE_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/voice/*.cpp")
  list(SORT BLT2_SW_VOICE_SOURCES)
  add_library(blt2_voice STATIC ${BLT2_SW_VOICE_SOURCES})
  target_include_directories(blt2_voice PUBLIC "${BLT2_APP20_DIR}")
  target_link_libraries(blt2_voice PUBLIC blt2_app Threads::Threads PRIVATE blt2_opus blt2_speexdsp blt2_warnings)
endif()

# --- blt2_wmnet (Option-R relay transport) ---
set(WP2_DIR     "${BLT2_REPO_ROOT}/wp2")
set(WP2_NET_DIR "${WP2_DIR}/net_src")
add_library(blt2_wmnet STATIC
  "${WP2_NET_DIR}/wm_net.cpp"
  "${WP2_NET_DIR}/wm_net_codec.cpp"
  "${WP2_NET_DIR}/wm_net_crypto.cpp"
  "${WP2_NET_DIR}/wm_net_impair.cpp"
  "${WP2_NET_DIR}/wm_net_link.cpp")
target_include_directories(blt2_wmnet PUBLIC "${WP2_NET_DIR}")
target_compile_definitions(blt2_wmnet PRIVATE INADDR_LOOPBACK=0x7f000001UL)
target_link_libraries(blt2_wmnet PUBLIC Threads::Threads)
set_target_properties(blt2_wmnet PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)

# --- blt2_session (real EngineSession + Switch session adaptations + Layer A/C) ---
# G06 fix F3: session/*.cpp by glob, as the desktop build (cmake/blt2_app.cmake), so a new session file (v22_ram.cpp)
# links here too. Left out: session_stub.cpp (the cloud stub) and the two files the Switch replaces with its forks in
# session/switch/ (save_file.cpp -> save_file_switch.cpp, sdl_io.cpp -> sdl_io_switch.cpp).
file(GLOB BLT2_SW_SESSION_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/session/*.cpp")
list(FILTER BLT2_SW_SESSION_SOURCES EXCLUDE REGEX "/(save_file|sdl_io|session_stub)\\.cpp$")
# [3.5 SEY-10] session/spect_link.cpp (in the glob above) decodes the spectator lane with spect/splr.cpp, as cmake/blt2_app.cmake lists it
list(APPEND BLT2_SW_SESSION_SOURCES "${BLT2_APP20_DIR}/spect/splr.cpp")
list(SORT BLT2_SW_SESSION_SOURCES)
file(GLOB BLT2_SW_SESSION_SWITCH_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/session/switch/*.cpp")
list(SORT BLT2_SW_SESSION_SWITCH_SOURCES)
foreach(_fork save_file_switch.cpp sdl_io_switch.cpp)
  if(NOT EXISTS "${BLT2_APP20_DIR}/session/switch/${_fork}")
    message(FATAL_ERROR "[blt2][switch] session/switch/${_fork} is missing: it replaces a session file left out above")
  endif()
endforeach()
# [v22-replay] replay playback needs layer C's replay hook (docs/V22_REPLAY_WIRE.md request R1), as cmake/blt2_app.cmake;
# the Nintendo-derived wm_ds_hle.cpp is absent in the cloud (stub link check): no playback there
set(WP2_NET_CLEAN_DIR "${WP2_DIR}/net_src_clean")
set(_blt2_lc_replay "")
if(BLT2_WM_LAYER STREQUAL "old" AND EXISTS "${WP2_NET_DIR}/wm_ds_hle.cpp")
  file(STRINGS "${WP2_NET_DIR}/wm_ds_hle.cpp" _blt2_lc_replay REGEX "nds_wm_ds_replay_begin")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${WP2_NET_DIR}/wm_ds_hle.cpp")
elseif(BLT2_WM_LAYER STREQUAL "clean")
  set(_blt2_lc_replay ON)   # P2-3: the clean layer C has replay playback
endif()
if(_blt2_lc_replay)
  message(STATUS "[blt2][switch] layer C carries the replay hook (R1): replay playback on")
else()
  message(STATUS "[blt2][switch] layer C has no replay hook (docs/V22_REPLAY_WIRE.md R1): replays record, playback is off")
endif()
# the real session's settings, shared by blt2_session and (stub builds) its compile check
function(blt2_sw_session_settings _t)
  target_compile_definitions(${_t} PRIVATE
    BLT2_IDENTITY_SCOPE="R")
  if(BLT2_V3_SETUP)   # [v3 app polish, VP-3] the CLI window's title in session/switch/sdl_io_switch.cpp
    target_compile_definitions(${_t} PRIVATE BLT2_V3_SETUP=1)
  endif()
  # [v3 r-host, RH-0] ... which also depends on the channel: without this the live NRO kept "Octoblast TEST (CLI)" and
  # package_v3.sh refused every live build ("the ELF still has the TEST constants")
  if(BLT2_CHANNEL STREQUAL "live")
    target_compile_definitions(${_t} PRIVATE BLT2_CHANNEL_LIVE=1)
  endif()
  if(BLT2_SW_ROOM_MEMBER)
    # Switch B2 (switch_room_class.cmake): the desktop's lockstep policy, so session/net_identity.cpp prints the class
    # token for the Switch's A64 JIT (kLockstepClass) and rooms run the JIT (ruling 38), as on the desktop
    target_compile_definitions(${_t} PRIVATE BLT2_ENGINE_POLICY_LOCKSTEP=1)
  endif()
  target_include_directories(${_t}
    PUBLIC  "${BLT2_APP20_DIR}"
    PRIVATE "${WP2_DIR}/shim"
            "${WP2_NET_DIR}"
            "${BLT2_APP20_DIR}/session"
            "${BLT2_SW_ID_GEN_DIR}")
  if(BLT2_WM_LAYER STREQUAL "clean")
    target_include_directories(${_t} PRIVATE "${WP2_NET_CLEAN_DIR}")
    target_compile_definitions(${_t} PRIVATE BLT2_WM_LAYER_CLEAN=1)
  endif()
  target_include_directories(${_t} SYSTEM PRIVATE
    "${BLT2_SW_CORE_DIR}/src")
  target_link_libraries(${_t} PUBLIC core blt2_wmnet SDL2::SDL2)
  if(BLT2_SW_GL)
    # SW-2D S2: the GL renderer seam of session/emu_session.cpp ([sw2d-s2]) and the core's glad
    target_compile_definitions(${_t} PRIVATE BLT2_RENDERER_GL=1)
    target_link_libraries(${_t} PUBLIC blt2_sw_glad)
  endif()
  set_target_properties(${_t} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS ON)
  if(_blt2_lc_replay)   # [v22-replay] layer C carries the replay hook (request R1): replay playback compiled in
    target_compile_definitions(${_t} PRIVATE BLT2_LAYERC_REPLAY=1)
  endif()
endfunction()
set_source_files_properties(${BLT2_SW_SESSION_SWITCH_SOURCES}
  PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra")
if(BLT2_WM_LAYER STREQUAL "clean")
  # P2-4 b (CLEAN-P2-2-JUDGE1): every top-level .cpp of the clean layers (tests live in net_src_clean/tests/)
  file(GLOB _blt2_wm_sources CONFIGURE_DEPENDS "${WP2_NET_CLEAN_DIR}/*.cpp")
else()
  set(_blt2_wm_sources "${WP2_NET_DIR}/wm_hle.cpp" "${WP2_NET_DIR}/wm_ds_hle.cpp")
endif()
if(NOT BLT2_SWITCH_SESSION_STUB)
  add_library(blt2_session STATIC
    ${BLT2_SW_SESSION_SOURCES}
    ${BLT2_SW_SESSION_SWITCH_SOURCES}
    ${_blt2_wm_sources}
    "${WP2_NET_DIR}/sha1.cpp")
  blt2_sw_session_settings(blt2_session)
else()
  # SW-2D S2 cloud link check: the desktop stub session (test patterns, a real wmnet relay link in rooms) + the Switch
  # save fork + the stub's process-level entry points (host/switch/switch_stub_seams.cpp). No emulator.
  set(_stub_sources
    "${BLT2_APP20_DIR}/session/session_stub.cpp"
    "${BLT2_APP20_DIR}/session/v22_ram.cpp"
    "${BLT2_APP20_DIR}/session/switch/save_file_switch.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/switch_stub_seams.cpp")
  # the presenter's GL table (in blt2_session otherwise): gl builds, and [v3-upscale] the soft build's filter mode
  list(APPEND _stub_sources "${BLT2_APP20_DIR}/session/gl_api.cpp")
  add_library(blt2_session STATIC ${_stub_sources})
  target_include_directories(blt2_session PUBLIC "${BLT2_APP20_DIR}")
  target_compile_definitions(blt2_session PRIVATE BLT2_STUB_WMNET=1)
  target_link_libraries(blt2_session PUBLIC blt2_wmnet SDL2::SDL2)
  # every translation unit of the real session that compiles without the Nintendo-derived layer A/C files, against the
  # same core tree and flags; not linked (cmake --build ... --target blt2_session_compile_check)
  set(_cc_sources ${BLT2_SW_SESSION_SOURCES} ${BLT2_SW_SESSION_SWITCH_SOURCES} "${WP2_NET_DIR}/sha1.cpp")
  add_library(blt2_session_compile_check OBJECT EXCLUDE_FROM_ALL ${_cc_sources})
  blt2_sw_session_settings(blt2_session_compile_check)
endif()

# --- Switch host executable & NRO ---
add_executable(blt2_app20_switch
  "${CMAKE_CURRENT_LIST_DIR}/main_switch.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/swkbd_bridge.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/clock_hold.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/crash_exit.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/session_zero_alloc.cpp"   # RC 2.2 fix: sessions built from zeroed memory (link wraps below)
  "${CMAKE_CURRENT_LIST_DIR}/swboot.cpp"               # [v3.1 SWBOOT] room -> match: meters, ROM cache, draw throttle
  "${CMAKE_CURRENT_LIST_DIR}/sw2d_perf.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/sw1200_policy.cpp"         # [v3.1 SW-1200] 2D workers and the play clock (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/spect_switch.cpp"          # [3.5 SEY-10] the spectator link of this host and its memory guard (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/gpu_policy.cpp"            # [v3.1 GPU] the GPU clock for HQx / xBRZ (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/filter_check.cpp"          # [v3.1 FILTCHK] the honest filter check (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/xbrz_tune.cpp"             # [v3.1 XBRZDEF] the filter passes from the NRO tokens (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/swkbd_inline.cpp"          # Switch B2: the inline keyboard (rooms)
  "${CMAKE_CURRENT_LIST_DIR}/switch_room_policy.cpp"    # Switch B2: keyboard path, auto-unready, K1 pause watch
  "${CMAKE_CURRENT_LIST_DIR}/docked_stylus.cpp"         # v3 Switch polish KS-ZR: the stylus and its cursor
  "${CMAKE_CURRENT_LIST_DIR}/switch_buttons.cpp"        # v3 Switch polish: button roles, voice push-to-talk default ZL
  "${CMAKE_CURRENT_LIST_DIR}/exit_lock.cpp"             # v3 Switch polish KS-T9: HOME -> X as a clean exit
  "${CMAKE_CURRENT_LIST_DIR}/auto_sleep_owner.cpp"      # [v3.1 SWSLEEP] auto-sleep off in network rooms (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/socket_pool.cpp")          # console C3 fix: the BSD socket buffer pool (V3_LANHOST §11)
# [3.5 CILA-SWPERF REL30-SPIKE] the F4 S0 console spike (lansrv_spike.*, NRO token "lansrvspike": a UDP+TCP listener on the
# lobby port writing sdmc:/switch/blt2_20/lansrv_spike.txt) is a console-session test tool: OFF in every shipped NRO (the
# token is then ignored and the spike is not even linked), ON only for a test set that needs it
# (-DBLT2_SWITCH_LANSRV_SPIKE=ON, docs/V3_T1.md). host/switch only: no room identity input.
option(BLT2_SWITCH_LANSRV_SPIKE "Link the hidden F4 S0 LAN-server console spike (token lansrvspike); test sets only" OFF)
if(BLT2_SWITCH_LANSRV_SPIKE)
  target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lansrv_spike.cpp")
endif()
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_LANSRV_SPIKE=$<BOOL:${BLT2_SWITCH_LANSRV_SPIKE}>)
message(STATUS "app20 switch: console spike BLT2_SWITCH_LANSRV_SPIKE=${BLT2_SWITCH_LANSRV_SPIKE} (default OFF: the token lansrvspike is ignored)")
# the DS presenter (shared with the desktop host) and the GL window helpers: gl builds, and [v3-upscale] the soft build's
# display filters (present/: the GPU passes, the 59.5 FPS check and watchdog)
file(GLOB BLT2_SW_PRESENT_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/present/*.cpp")
target_sources(blt2_app20_switch PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}/switch_gl.cpp"
  "${CMAKE_CURRENT_LIST_DIR}/display_mode.cpp"   # [V3-SWFILTER] the two display modes and the filter state (host tests)
  "${CMAKE_CURRENT_LIST_DIR}/gl_standard.cpp"    # [v3.1 PRES34] Standart in the GL present mode ("glstd", host tests)
  "${BLT2_APP20_DIR}/host/desktop/gl_present.cpp"
  "${BLT2_APP20_DIR}/host/desktop/analysis_job.cpp"   # [3.7 P-ANALIZ] «Analiz» (host/common/analysis_runner.h)
  ${BLT2_SW_PRESENT_SOURCES})
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_FLAVOUR="${BLT2_SWITCH_FLAVOUR}"
  BLT2_SWITCH_RENDERER="${BLT2_RENDERER}" BLT2_SWITCH_SESSION_STUB=$<BOOL:${BLT2_SWITCH_SESSION_STUB}>)
# [v3 T1] ruling 69 (docs/V3_HOST_ROUNDOK_PLAN.md §4): may this Switch host? Each stayed OFF until its stage. F3
# (İnternet rooms) is ON since stage 4 (owner "aç" after console session C2, 4 Nov 2026; docs/V3_T2.md §29). F4 (LAN
# rooms) is ON since stage 5: console session C3 passed on 5 Nov 2026 with the socket pool fix (V3_LANHOST §11: probe 25
# of 32 TCP sockets, a 6.7-min Switch-hosted LAN match, a VPS match; docs/V3_T2.md §32), and PLAN 8.1 ruling 90 ships
# Switch İnternet AND LAN hosting in 3.0. The NRO name tokens inethost / noinethost and lanhost / nolanhost override
# them; the "no" token wins (the way back; hosting_knobs.h). host/switch only, so no room identity input changes either
# way. A tree configured before a stage keeps OFF in its cache: reconfigure it with -UBLT2_SWITCH_INET_HOST
# -UBLT2_SWITCH_LAN_HOST (tools/pkg/build_v3_packages.sh does).
option(BLT2_SWITCH_INET_HOST "The Switch may create Internet rooms (ruling 69 F3; AppConfig::console_inet_host)" ON)
option(BLT2_SWITCH_LAN_HOST "The Switch may host LAN rooms (ruling 69 F4: the in-process server, lan_host_switch.h)" ON)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_INET_HOST=$<BOOL:${BLT2_SWITCH_INET_HOST}>
  BLT2_SWITCH_LAN_HOST=$<BOOL:${BLT2_SWITCH_LAN_HOST}>)
message(STATUS "app20 switch: hosting knobs BLT2_SWITCH_INET_HOST=${BLT2_SWITCH_INET_HOST} BLT2_SWITCH_LAN_HOST=${BLT2_SWITCH_LAN_HOST}")
# [v3.1 SWPARTY] PLAN 8.1 ruling 73 (bomberman-lt2/docs/release/V3_SWPARTY_PLAN.md C2; docs/v31/w1_SWPARTY.md): may the
# Parti board take its local players into a LAN / İnternet room (AppConfig::console_online_party, 3.0's C1)? ON since
# PLAN 8.1 ruling 153 (plan C5; console sessions of 10 Nov 2026: 8 players on 5 Switches with the extra players added in
# the room, and one Switch with 4 controllers on the TEST internet unit, "doğru çalışıyor"). The NRO name tokens
# noswparty (wins: the way back) / swparty (still accepted, a no-op) override it (swparty.h). Also the [swparty][npad] /
# [swparty][pump] logs, the C3b handheld hint and "only P1 drives menus". host/switch only: no room identity input. A
# tree configured before ruling 153 keeps OFF in its cache (XR-CACHE): configure a fresh directory or pass
# -UBLT2_SWITCH_ONLINE_PARTY.
option(BLT2_SWITCH_ONLINE_PARTY "The Switch's Parti board may join rooms with its local players (ruling 73; AppConfig::console_online_party)" ON)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_ONLINE_PARTY=$<BOOL:${BLT2_SWITCH_ONLINE_PARTY}>)
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/swparty.cpp")
message(STATUS "app20 switch: online party BLT2_SWITCH_ONLINE_PARTY=${BLT2_SWITCH_ONLINE_PARTY} (default ON, ruling 153; NRO tokens noswparty = the way back, swparty accepted)")
# [v3.1 PRES34] (docs/v31/w1_PRES34.md, ACIK_ISLER SW-PRES34): Standart through the GL present mode of the display filters
# instead of the SDL_Renderer window (whose opengles2 driver blocks ~13 ms of CPU every 34 frames at 1224 MHz). ON since
# PLAN 8.1 ruling 147 (console 31e, 10 Nov 2026: frames over 20 ms 214 -> 24 in 3 min, 0 underruns); the NRO
# name tokens glstd / noglstd override it ("no" wins: noglstd is the way back, gl_standard.h). Soft builds only.
# host/switch only: no room identity input. A tree configured before ruling 147 keeps OFF in its cache (XR-CACHE):
# configure a fresh directory or pass -UBLT2_SWITCH_GL_STANDARD.
option(BLT2_SWITCH_GL_STANDARD "Standart is drawn through the GL present mode (PRES34-GL; gl_standard.h)" ON)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_GL_STANDARD=$<BOOL:${BLT2_SWITCH_GL_STANDARD}>)
message(STATUS "app20 switch: Standart in the GL present mode BLT2_SWITCH_GL_STANDARD=${BLT2_SWITCH_GL_STANDARD} (default ON, ruling 147; NRO tokens glstd / noglstd = the way back; Standart sync on by default, ruling 152, nostdsync = the way back)")
# [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98; gpu_policy.h): the GPU at 768 MHz while HQx or xBRZ is on
# screen in game (and in their 3 s check), handheld; the system's GPU clock everywhere else and docked. ON since PLAN 8.1
# ruling 127 (9 Nov 2026, console: the handheld HQx check 59.12 -> 60.00 FPS at 768 MHz, play at 60); the NRO name tokens
# gpu768 / gpu921 (test only) / nogpu (wins: the 3.1 behaviour) override it, gpu921dock (test only, [v3.1 XBRZPERF]) adds
# 921.6 MHz docked. host/switch only: no room identity input.
option(BLT2_SWITCH_GPU_BOOST "The Switch holds the GPU at 768 MHz for HQx / xBRZ in the hand (gpu_policy.h)" ON)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_GPU_BOOST=$<BOOL:${BLT2_SWITCH_GPU_BOOST}>)
message(STATUS "app20 switch: GPU boost for HQx / xBRZ BLT2_SWITCH_GPU_BOOST=${BLT2_SWITCH_GPU_BOOST} (NRO tokens gpu768 / gpu921 / nogpu / gpu921dock)")
if(NINTENDO_SWITCH)
  # G06 fix F4: every abort() (any thread: libstdc++, assert, the core's JIT "FATAL", adapter.cpp) and every _exit()
  # while a session's JIT mapping is live (or from a worker thread) end the process (crash_exit.cpp), instead of
  # returning into hbloader with the JIT code mapping still in place (the E10 23:43 Atmosphere-fatal class).
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=abort" "-Wl,--wrap=_exit")
  # RC 2.2 console fix (session_zero_alloc.h): every operator new form the program links (nm: new, new[], new(nothrow),
  # new[](nothrow), new(align_val_t); the NDS is new(align_val_t)) goes through session_zero_alloc.cpp, which zero-fills
  # the blocks the main thread gets while main_switch.cpp builds a session. A second session of a launch otherwise
  # inherited the first one's freed NDS block (GCC drops session/emu_session.cpp's memset before the placement new).
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=_Znwm" "-Wl,--wrap=_Znam" "-Wl,--wrap=_ZnwmRKSt9nothrow_t"
    "-Wl,--wrap=_ZnamRKSt9nothrow_t" "-Wl,--wrap=_ZnwmSt11align_val_t")
  # [v3.1 SWFREEZE] (sdl_thread_prio.h, docs/v31/w1_SWFREEZE.md): devkitPro SDL 2.28.5 runs its audio thread
  # (TIME_CRITICAL) at Horizon priority 0x3B, below the emulation thread (0x2B, SDL HIGH) and the 2D workers (0x2C). A Parti Modu match's
  # boot fast-forward with 2 workers starved it until its PlayDevice wait could never end: no game sound, then
  # SDL_CloseAudioDevice hung the Tab-menu quit (10 Nov). The wrapper gives TIME_CRITICAL 0x2A (3.5 SWFREEZE-R1; 3.1 had 0x2B, a tie with the emulation thread), core 2
  # preferred; every other SDL priority goes to the port's own function (__real_). tests/test_sdl_audio_prio.cpp reads
  # this line.
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=SDL_SYS_SetThreadPriority")
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SDL_PRIO_WRAP=1)
  # [3.5 SW-FREEZE2] (sdl_audio_guard.h, docs/v35/SW-FREEZE2.md): the SDL audio device's close never waits without a bound
  # (poll the audio thread's heartbeat, then the real close on a helper thread with a budget; a dead device stays open, audio
  # is off for the rest of the run, SDL_Quit / SDL_QuitSubSystem skip the audio subsystem), and the heartbeat in front of the
  # callback also feeds the perf CSV's aud_* columns. tests/test_sdl_audio_guard.cpp reads these lines.
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=SDL_OpenAudioDevice" "-Wl,--wrap=SDL_CloseAudioDevice"
    "-Wl,--wrap=SDL_QuitSubSystem" "-Wl,--wrap=SDL_Quit")
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SDL_AUDIO_GUARD=1)
  # [3.7 X-KONSOL H-118] (controller_screen.h): the system's controller screen, which SDL opens from its event pump, beside a room's game
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=hidLaShowControllerSupportForSystem")
endif()
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/controller_screen.cpp")
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/sdl_thread_prio.cpp")   # [v3.1 SWFREEZE] the log line
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/sdl_audio_guard.cpp")   # [3.5 SW-FREEZE2] the guard
# [v3.1 SWBOOT] (swboot.h, docs/v31/w1_SWBOOT.md) gba::sha1 (wp2/net_src/sha1.cpp, frozen, unchanged) is link-wrapped: a call
# whose bytes are the cached ROM image byte for byte gets the image's digest, computed once per app run by the real
# function; every other call is the real function. The two SHA-1s of the ROM in each room construct (core_start's
# rom_known, layer A's relay ROM SHA-1) then cost a compare. The stub session links no gba::sha1: no wrap there.
if(NINTENDO_SWITCH AND NOT BLT2_SWITCH_SESSION_STUB)
  target_link_options(blt2_app20_switch PRIVATE "-Wl,--wrap=_ZN3gba4sha1EPKvm")
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWBOOT_SHA1=1)
else()
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWBOOT_SHA1=0)
endif()
target_include_directories(blt2_app20_switch PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}"
  "${BLT2_APP20_DIR}"
  "${BLT2_SW_ID_GEN_DIR}")   # Switch B2: blt2_static_identity.h (the room class line in the boot log)
target_link_libraries(blt2_app20_switch PRIVATE
  blt2_ui
  blt2_app
  blt2_session
  blt2_imgui_sdl
  SDL2::SDL2
  Threads::Threads
  blt2_warnings)
# [v3-switch-voice] the host's voice files: the portable decisions and owners (host tests: tests/), the libnx side
# (voice_nx.cpp, audin_client.c: the spike's own audin:u client, never libnx's audinInitialize)
if(BLT2_SWITCH_VOICE_IN_APP)
  target_sources(blt2_app20_switch PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/voice_host_switch.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/voice_switch_core.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/voice_capture_owner.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/voice_out_owner.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/voice_pcm.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/voice_nx.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/audin_client.c")
  set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/audin_client.c" PROPERTIES COMPILE_OPTIONS "-std=gnu11")
  target_link_libraries(blt2_app20_switch PRIVATE blt2_voice)
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_VOICE_IN_APP=1)
else()
  target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_VOICE_IN_APP=0)
endif()

# --- [v3 lanhost] ruling 69 F4 (docs/V3_LANHOST.md, stage 5 commit 7): the in-process LAN server ---
# app20/lansrv's sans-IO core and its poll() shell (every lansrv/src file but the desktop program's main), compiled once
# here; the files lansrv reuses read-only come from this build's own libraries: the frozen B2W/2 codec and crypto
# (blt2_wmnet), the lobby JSON (blt2_app) and the B2V/1 voice wire (blt2_voice; compiled in when this build has no voice).
# Always linked (the NRO token "lanhost" turns hosting on in a build whose BLT2_SWITCH_LAN_HOST is OFF); it runs only when
# main_switch.cpp makes the lan_host object. Floating point as lansrv's own build (the automatic-L replay rounds as Rust).
file(GLOB BLT2_SW_LANSRV_SOURCES CONFIGURE_DEPENDS "${BLT2_APP20_DIR}/lansrv/src/*.cpp")
list(FILTER BLT2_SW_LANSRV_SOURCES EXCLUDE REGEX "/main_lansrv\\.cpp$")
list(SORT BLT2_SW_LANSRV_SOURCES)
add_library(blt2_lansrv STATIC ${BLT2_SW_LANSRV_SOURCES})
if(NOT BLT2_SWITCH_VOICE_IN_APP)
  target_sources(blt2_lansrv PRIVATE "${BLT2_APP20_DIR}/voice/wire.cpp" "${BLT2_APP20_DIR}/voice/crypto.cpp")
endif()
target_include_directories(blt2_lansrv PUBLIC "${BLT2_APP20_DIR}/lansrv/src" "${BLT2_APP20_DIR}")
target_compile_options(blt2_lansrv PRIVATE -ffp-contract=off -fno-fast-math -Wno-unused-parameter)
set_target_properties(blt2_lansrv PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(blt2_lansrv PUBLIC blt2_wmnet blt2_app Threads::Threads PRIVATE blt2_warnings)
if(BLT2_SWITCH_VOICE_IN_APP)
  target_link_libraries(blt2_lansrv PUBLIC blt2_voice)
endif()
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/lan_host_switch.cpp")
# [v3.1 LDN-5] (docs/v31/w1_LDN5.md, V31_LDN_PLAN): LAN rooms over Nintendo local wireless behind the NRO token "ldnlan"
# (ldn/ldn_mode.h); always linked, idle without the token. host/switch only: no room identity input.
# [v3.1 LDN-7] (docs/v31/w1_LDN7.md): the "Wi-Fi | Kablosuz (yalnız Switch)" selector on LAN'da Oyna (ldn/ldn_ui.h). ON: the
# selector is shown and starts on Wi-Fi (ldn:u opens only when Kablosuz is picked); the NRO tokens ldnlan (on, Kablosuz
# first: LDN-5's test override) and noldn (off, wins: LAN'da Oyna exactly as in 3.0) override it. Evidence for ON: LDN-6
# (two Switches, both ways, 9 Nov) and the desk tests that Wi-Fi makes no ldn:u call; the owner decides the shipped default.
option(BLT2_SWITCH_LDN "LAN'da Oyna shows the Wi-Fi | Kablosuz selector (Nintendo local wireless, ldn/ldn_ui.h)" ON)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_SWITCH_LDN=$<BOOL:${BLT2_SWITCH_LDN}>)
message(STATUS "app20 switch: Kablosuz selector BLT2_SWITCH_LDN=${BLT2_SWITCH_LDN} (NRO tokens ldnlan / noldn)")
file(GLOB BLT2_SW_LDN_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/ldn/*.cpp")
list(SORT BLT2_SW_LDN_SOURCES)
target_sources(blt2_app20_switch PRIVATE ${BLT2_SW_LDN_SOURCES} "${CMAKE_CURRENT_LIST_DIR}/ldn/ldn_mitm_nx.c")
set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/ldn/ldn_mitm_nx.c" PROPERTIES COMPILE_OPTIONS "-std=gnu11")
# SW-MAC: real entropy for app/settings_store.cpp (guest MAC) and voice/engine.cpp (libnx randomGet)
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/entropy_switch.cpp")
# [3.5 EVT-2] the console's own time zone for the event calendar (libnx time service; docs/v35/EVT-2.md)
target_sources(blt2_app20_switch PRIVATE "${CMAKE_CURRENT_LIST_DIR}/evt_zone_switch.cpp")
target_link_libraries(blt2_app20_switch PRIVATE blt2_lansrv)
# [3.7 P-YEREL-PARTI] the Party match's server recording (lansrv/src/party_rec.h; glue in host/common/app_config_fill.h)
target_compile_definitions(blt2_app20_switch PRIVATE BLT2_PARTY_REC=1)

if(NINTENDO_SWITCH)
  set(BLT2_SWITCH_ROMFS_DIR "${CMAKE_CURRENT_BINARY_DIR}/romfs")
  if(BLT2_V3_SETUP)   # [3.7 V-LISANS] with romfs:/LICENSES (the name and version of the NACP)
    blt2_stage_switch_romfs("${BLT2_SWITCH_ROMFS_DIR}" "${BLT2_APP20_DIR}/assets" "${BLT2_SWITCH_NACP_TITLE}" "${BLT2_SWITCH_NACP_VERSION}")
  else()
    blt2_stage_switch_romfs("${BLT2_SWITCH_ROMFS_DIR}" "${BLT2_APP20_DIR}/assets")
  endif()
  # soft: blt2_app20_switch.nro, "BLT2 2.2 Switch" (Switch B1). gl: its own name and hbmenu title (test only, never
  # shipped: PLAN 8.1 ruling 56). The stub: a name and title that cannot be mistaken for a console build.
  if(BLT2_SWITCH_SESSION_STUB)
    set(BLT2_SWITCH_NACP_TITLE "BLT2 STUB ${BLT2_RENDERER} (cloud link check)")
    blt2_package_switch_app(blt2_app20_switch "${BLT2_SWITCH_ROMFS_DIR}" "blt2_app20_switch_stub_${BLT2_RENDERER}")
  # [CLEAN-TAK-1] a clean-layer build (BLT2_WM_LAYER=clean) is a product NRO like an old one (3.5 ships the clean layers, owner
  # ruling of 1 Dec 2026): the same name and title rules; its identity (wm=clean) keeps it out of old-layer rooms
  elseif(BLT2_SW_GL)
    set(BLT2_SWITCH_NACP_TITLE "${BLT2_SWITCH_NACP_TITLE} GL")
    blt2_package_switch_app(blt2_app20_switch "${BLT2_SWITCH_ROMFS_DIR}" "blt2_app20_switch_gl")
  else()
    blt2_package_switch_app(blt2_app20_switch "${BLT2_SWITCH_ROMFS_DIR}")
  endif()
endif()
