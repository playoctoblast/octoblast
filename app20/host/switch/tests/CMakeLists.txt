cmake_minimum_required(VERSION 3.22)
project(blt2_switch_host_tests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

set(BLT2_IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/imgui")

add_executable(test_swkbd_bridge
  test_swkbd_bridge.cpp
  ../swkbd_bridge.cpp
  ../clock_hold.cpp
  "${BLT2_IMGUI_DIR}/imgui.cpp"
  "${BLT2_IMGUI_DIR}/imgui_draw.cpp"
  "${BLT2_IMGUI_DIR}/imgui_tables.cpp"
  "${BLT2_IMGUI_DIR}/imgui_widgets.cpp"
)

target_include_directories(test_swkbd_bridge PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/.."
  "${BLT2_IMGUI_DIR}"
)

add_test(NAME swkbd_bridge_test COMMAND test_swkbd_bridge)

# [3.7 X-KONSOL H-024] when a text field opens the keyboard (kbd_open.h), on real ImGui fields
add_executable(test_kbd_open
  test_kbd_open.cpp
  ../swkbd_bridge.cpp
  "${BLT2_IMGUI_DIR}/imgui.cpp"
  "${BLT2_IMGUI_DIR}/imgui_draw.cpp"
  "${BLT2_IMGUI_DIR}/imgui_tables.cpp"
  "${BLT2_IMGUI_DIR}/imgui_widgets.cpp"
)
target_include_directories(test_kbd_open PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${BLT2_IMGUI_DIR}")
add_test(NAME kbd_open_test COMMAND test_kbd_open)

# G06 fix F5: the Switch save fork (session/switch/save_file_switch.cpp) with fsdev's rename semantics emulated
# (no rename onto an existing file): replace keeps a .bak until the new save is in place; recovery puts it back.
add_executable(test_save_file_switch
  test_save_file_switch.cpp
  ../../../session/switch/save_file_switch.cpp
)
target_include_directories(test_save_file_switch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_definitions(test_save_file_switch PRIVATE BLT2_SAVE_TEST_NO_RENAME_OVER=1)
add_test(NAME save_file_switch_test COMMAND test_save_file_switch "${CMAKE_CURRENT_BINARY_DIR}/save_test_dir")

# G06 fix F4: the crash record text (no stdio, no allocation) that the Switch writes before svcExitProcess.
# [V3-SWFILTER] once per channel: the banner names the program and the channel (2.x, v3 TEST, v3 live)
add_executable(test_crash_record
  test_crash_record.cpp
  ../crash_exit.cpp
)
target_include_directories(test_crash_record PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME crash_record_test COMMAND test_crash_record)
add_executable(test_crash_record_v3_test test_crash_record.cpp ../crash_exit.cpp)
target_include_directories(test_crash_record_v3_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_crash_record_v3_test PRIVATE BLT2_V3_SETUP=1)
add_test(NAME crash_record_v3_test_test COMMAND test_crash_record_v3_test)
add_executable(test_crash_record_v3_live test_crash_record.cpp ../crash_exit.cpp)
target_include_directories(test_crash_record_v3_live PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_crash_record_v3_live PRIVATE BLT2_V3_SETUP=1 BLT2_CHANNEL_LIVE=1)
add_test(NAME crash_record_v3_live_test COMMAND test_crash_record_v3_live)

# [V3-SWFILTER] the soft Switch host's two display modes and the filter state (display_mode.*, present/filter_guard.*)
# against a model of the console's SDL 2.28 + Mesa 20.1 (the 4 Nov abort on every GL -> SDL_Renderer switch)
add_executable(test_display_mode
  test_display_mode.cpp
  ../display_mode.cpp
  ../filter_check.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_display_mode PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_display_mode PRIVATE -Wall -Wextra)
add_test(NAME display_mode_test COMMAND test_display_mode)

# [v3.1 FILTCHK] (docs/v31/w1_FILTCHK.md): the honest filter check -- frame source and load plan, busy picture, load burner,
# cost numbers and the verdict line, then the check's decision over a frame-time model (benign vs loaded check)
add_executable(test_filter_check
  test_filter_check.cpp
  ../display_mode.cpp
  ../filter_check.cpp
  ../sw1200_policy.cpp
  ../clock_hold.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_filter_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_filter_check PRIVATE -Wall -Wextra)
add_test(NAME filter_check_test COMMAND test_filter_check)

# [v3.1 FILTCHK2] (docs/v31/w1_FILTCHK2.md): the check's load source (PlayLoad), its decisions and the 59.5 rules over the
# console's own frames (fixtures/sw1200_gov2 of 5 Nov and fixtures/filtchk2 of 6 Nov, made by sw1200/tools/*_fixtures.py),
# and the governor over a replay that does not play at 1x
add_executable(test_filtchk2_replay
  test_filtchk2_replay.cpp
  ../display_mode.cpp
  ../filter_check.cpp
  ../sw1200_policy.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_filtchk2_replay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_filtchk2_replay PRIVATE -Wall -Wextra)
add_test(NAME filtchk2_replay_test COMMAND test_filtchk2_replay "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sw1200_gov2"
         "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/filtchk2")

# [v3.1 PRES34] (docs/v31/w1_PRES34.md): Standart in the GL present mode ("glstd", gl_standard.h): the knob (glstd /
# noglstd; [v3.1 CILA3] the build default of ruling 147, stdsync), the log's present-path words, and the perf log's A/B
# lines (swap hitches, present / loop histograms)
add_executable(test_gl_standard
  test_gl_standard.cpp
  ../sw2d_perf.cpp
)
target_include_directories(test_gl_standard PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_gl_standard PRIVATE -Wall -Wextra)
# [v3.1 CILA3] ruling 147: the knob is also tested with the default the NRO really gets (the option's line in the Switch
# build file), so a flip of that line cannot go unnoticed
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt" _glstd_option REGEX "^option\\(BLT2_SWITCH_GL_STANDARD ")
if(_glstd_option MATCHES " ON\\)$")
  target_compile_definitions(test_gl_standard PRIVATE BLT2_GLSTD_BUILD_DEFAULT=1)
elseif(_glstd_option MATCHES " OFF\\)$")
  target_compile_definitions(test_gl_standard PRIVATE BLT2_GLSTD_BUILD_DEFAULT=0)
else()
  message(FATAL_ERROR "BLT2_SWITCH_GL_STANDARD: no option line with a default in ../CMakeLists.txt (found: ${_glstd_option})")
endif()
add_test(NAME gl_standard_test COMMAND test_gl_standard)
# ... and its picture against the SDL_Renderer window's Standart (sharp and smooth), on a desktop host with SDL2 and a GL
# driver: host/desktop/gl_present.cpp (unchanged) + gl_standard.cpp in a hidden OpenGL 3.3 core window vs SDL_RenderCopy
# in a hidden SDL_Renderer window ("opengl", "metal"). Exit 0 with "skipped" without a video driver. Registered only when
# SDL2 is found (no SDL2: nothing to compare with).
find_package(SDL2 CONFIG QUIET)
if(TARGET SDL2::SDL2)
  add_executable(test_gl_standard_gl
    test_gl_standard_gl.cpp
    ../gl_standard.cpp
    ../../desktop/gl_present.cpp
    ../../../session/gl_api.cpp
  )
  target_include_directories(test_gl_standard_gl PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
  target_compile_options(test_gl_standard_gl PRIVATE -Wall -Wextra)
  target_link_libraries(test_gl_standard_gl PRIVATE SDL2::SDL2)
  add_test(NAME gl_standard_gl_test COMMAND test_gl_standard_gl)
else()
  message(STATUS "gl_standard_gl_test: SDL2 not found, the picture comparison is not built")
endif()

# RC 2.2 console fix: the session zeroing window (session_zero_alloc.cpp) behind the Switch's operator new link wraps:
# zeroed and counted once while open, on the opening thread only, nested libsupc++ calls not twice.
find_package(Threads REQUIRED)
add_executable(test_session_zero_alloc
  test_session_zero_alloc.cpp
  ../session_zero_alloc.cpp
)
target_include_directories(test_session_zero_alloc PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(test_session_zero_alloc PRIVATE Threads::Threads)
add_test(NAME session_zero_alloc_test COMMAND test_session_zero_alloc)

# SW-A1: the profile-name save backup on the Switch (session/v22_ram.cpp with BLT2_V22_SWITCH_BACKUP=1 over the save fork's
# plain copy): byte-identical copy with a size check, no partial file on failure, and the empty backup the failed
# std::filesystem::copy_file left on the console (22 Oct) is not trusted.
add_executable(test_v22_backup_switch
  test_v22_backup_switch.cpp
  ../../../session/v22_ram.cpp
  ../../../session/switch/save_file_switch.cpp
)
target_include_directories(test_v22_backup_switch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_definitions(test_v22_backup_switch PRIVATE BLT2_V22_SWITCH_BACKUP=1)
add_test(NAME v22_backup_switch_test COMMAND test_v22_backup_switch "${CMAKE_CURRENT_BINARY_DIR}/v22_backup_test_dir")

# Switch B2: the host's room decisions (switch_room_policy.cpp): inline vs full-screen keyboard, auto-unready around a
# full-screen keyboard in a room, the K1 pause watch (HOME/sleep suspend the process: t_drop 5 s, lobby 25 s)
add_executable(test_room_policy
  test_room_policy.cpp
  ../switch_room_policy.cpp
)
target_include_directories(test_room_policy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME room_policy_test COMMAND test_room_policy)

# [v3 T1] ruling 69 F4 S0 (stage 1 commit 7): the console spike's portable part over loopback (ephemeral ports): benches,
# the discovery answer, ListRooms with an empty list, the result file. The frozen crypto and the lobby wire are read only.
add_executable(test_lansrv_spike
  test_lansrv_spike.cpp
  ../lansrv_spike.cpp
  ../../../app/lobby_proto.cpp
  ../../../app/json.cpp
  ../../../../wp2/net_src/wm_net_crypto.cpp
)
target_include_directories(test_lansrv_spike PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../.."
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../../wp2/net_src")
target_compile_definitions(test_lansrv_spike PRIVATE NDS_WMNET_PORTABLE_CRYPTO=1)   # the Switch's backend
target_link_libraries(test_lansrv_spike PRIVATE Threads::Threads)
add_test(NAME lansrv_spike_test COMMAND test_lansrv_spike "${CMAKE_CURRENT_BINARY_DIR}/lansrv_spike_test_dir")

# v3 Switch polish (docs/V3_SWITCH_POLISH.md): the docked stylus and its cursor (KS-ZR), the button roles and the
# Switch's voice push-to-talk default (never ZR), the exit lock and the exit path (KS-T9)
add_executable(test_docked_stylus
  test_docked_stylus.cpp
  ../docked_stylus.cpp
)
target_include_directories(test_docked_stylus PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME docked_stylus_test COMMAND test_docked_stylus)

# [W5-CILAUI] Q-2: the left stick as menu navigation (ui/stick_nav.h, header only)
add_executable(test_stick_nav test_stick_nav.cpp)
target_include_directories(test_stick_nav PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../.." "${BLT2_IMGUI_DIR}")
add_test(NAME stick_nav_test COMMAND test_stick_nav)

add_executable(test_switch_buttons
  test_switch_buttons.cpp
  ../switch_buttons.cpp
)
target_include_directories(test_switch_buttons PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME switch_buttons_test COMMAND test_switch_buttons)

# [v3-switch-voice] PLAN 8.1 ruling 71 (docs/V3_SWITCH_VOICE.md, gate G-M2): the voice host's portable parts: the capture
# conversion, the capture owner and the room output owner against fake audin:u / audout services (every service call on
# the owner thread, the slot rules), the per-frame decisions (ZL, the ZL + ZR gesture, resume, probes, device wishes)
add_executable(test_voice_switch_core
  test_voice_switch_core.cpp
  ../voice_capture_owner.cpp
  ../voice_out_owner.cpp
  ../voice_pcm.cpp
  ../voice_switch_core.cpp
)
target_include_directories(test_voice_switch_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_voice_switch_core PRIVATE -Wall -Wextra)
target_link_libraries(test_voice_switch_core PRIVATE Threads::Threads)
add_test(NAME voice_switch_core_test COMMAND test_voice_switch_core)

add_executable(test_exit_lock
  test_exit_lock.cpp
  ../exit_lock.cpp
)
target_include_directories(test_exit_lock PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
add_test(NAME exit_lock_test COMMAND test_exit_lock)

# [v3 stage 4] ruling 69: the hosting knobs (hosting_knobs.h) and the shipped defaults, read from the option() lines of
# ../CMakeLists.txt (F3 BLT2_SWITCH_INET_HOST ON since stage 4, F4 BLT2_SWITCH_LAN_HOST ON since stage 5 / console C3,
# docs/V3_T2.md §32). The NRO tokens "noinethost" and "nolanhost" must still turn each off (the way back).
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt" _hk_src)   # whole text: the option lines hold ';'
set(_hk_inet "")
set(_hk_lan "")
if(_hk_src MATCHES "\noption\\(BLT2_SWITCH_INET_HOST [^\n]* (ON|OFF)\\)\n")
  set(_hk_inet "${CMAKE_MATCH_1}")
endif()
if(_hk_src MATCHES "\noption\\(BLT2_SWITCH_LAN_HOST [^\n]* (ON|OFF)\\)\n")
  set(_hk_lan "${CMAKE_MATCH_1}")
endif()
if(_hk_inet STREQUAL "" OR _hk_lan STREQUAL "")
  message(FATAL_ERROR "hosting_knobs_test: no option(BLT2_SWITCH_INET_HOST / BLT2_SWITCH_LAN_HOST ... ON|OFF) line in ../CMakeLists.txt")
endif()
add_executable(test_hosting_knobs
  test_hosting_knobs.cpp
  ../sw2d_perf.cpp
)
target_include_directories(test_hosting_knobs PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_hosting_knobs PRIVATE BLT2_TEST_INET_DEFAULT=$<BOOL:${_hk_inet}>
  BLT2_TEST_LAN_DEFAULT=$<BOOL:${_hk_lan}>)
target_compile_options(test_hosting_knobs PRIVATE -Wall -Wextra)
add_test(NAME hosting_knobs_test COMMAND test_hosting_knobs)
message(STATUS "hosting_knobs_test: shipped defaults BLT2_SWITCH_INET_HOST=${_hk_inet} BLT2_SWITCH_LAN_HOST=${_hk_lan}")

# [v3.1 SWPARTY] ruling 73 (docs/v31/w1_SWPARTY.md): the online-party knob (swparty / noswparty, its shipped default read
# from ../CMakeLists.txt: ON since ruling 153, docs/v31/w1_DEFAULTS153.md), the [swparty][npad] / [swparty][pump] lines,
# the C3b merge, "only P1 drives menus"
set(_sp_default "")
if(_hk_src MATCHES "\noption\\(BLT2_SWITCH_ONLINE_PARTY [^\n]* (ON|OFF)\\)\n")
  set(_sp_default "${CMAKE_MATCH_1}")
endif()
if(_sp_default STREQUAL "")
  message(FATAL_ERROR "swparty_test: no option(BLT2_SWITCH_ONLINE_PARTY ... ON|OFF) line in ../CMakeLists.txt")
endif()
message(STATUS "swparty_test: shipped default BLT2_SWITCH_ONLINE_PARTY=${_sp_default}")
add_executable(test_swparty
  test_swparty.cpp
  ../swparty.cpp
  ../sw2d_perf.cpp
)
target_include_directories(test_swparty PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_swparty PRIVATE BLT2_TEST_ONLINE_PARTY_DEFAULT=$<BOOL:${_sp_default}>)
target_compile_options(test_swparty PRIVATE -Wall -Wextra)
add_test(NAME swparty_test COMMAND test_swparty)

# Switch B2: the room identity gate (tools/check_room_identity.sh: the Switch's room identity equals the desktop app's for
# FreeBIOS and, with BLT2_ROOM_ID_BIOS_DIR, the owner's BIOS folder). It compares two built programs, so it is registered
# only when both are given:
#   -DBLT2_ROOM_ID_DESKTOP_BIN=<desktop build>/blt2
#   -DBLT2_ROOM_ID_SWITCH_BIN=<tests/host_session build>/blt2_switch_session_host
#   optional: -DBLT2_ROOM_ID_DESKTOP_BUILD=<desktop build dir> -DBLT2_ROOM_ID_NRO_BUILD=<Switch NRO build dir>
#             -DBLT2_ROOM_ID_BIOS_DIR=<folder with bios7.bin, bios9.bin, firmware.bin>
if(BLT2_ROOM_ID_DESKTOP_BIN AND BLT2_ROOM_ID_SWITCH_BIN)
  set(_rid_args --desktop-bin "${BLT2_ROOM_ID_DESKTOP_BIN}" --switch-bin "${BLT2_ROOM_ID_SWITCH_BIN}")
  if(BLT2_ROOM_ID_DESKTOP_BUILD)
    list(APPEND _rid_args --desktop-build "${BLT2_ROOM_ID_DESKTOP_BUILD}")
  endif()
  if(BLT2_ROOM_ID_NRO_BUILD)
    list(APPEND _rid_args --nro-build "${BLT2_ROOM_ID_NRO_BUILD}")
  endif()
  if(BLT2_ROOM_ID_BIOS_DIR)
    list(APPEND _rid_args --bios-dir "${BLT2_ROOM_ID_BIOS_DIR}")
  endif()
  add_test(NAME room_identity_equal COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/../tools/check_room_identity.sh" ${_rid_args})
endif()

# [v3 lanhost] ruling 69 F4, stage 5 commit 7 (docs/V3_LANHOST.md): the Switch's in-process LAN server (lan_host_switch.cpp
# + app20/lansrv) on 127.0.0.1: the relay-child object alone, and the real AppMachine as a Switch host with a desktop that
# joins. app/*.cpp and the vendored zstd as the Switch build compiles them; the frozen codec and crypto (the Switch's
# portable crypto backend), the lobby JSON and the B2V/1 wire read only; app_tests' runner (main.cpp, test_main.h,
# test_util.h) reused read only. Ports: LANHOST_TEST_PORT (default 29700) .. +2.
enable_language(C)
set(_lh_app20 "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
file(GLOB_RECURSE _lh_app_sources CONFIGURE_DEPENDS "${_lh_app20}/app/*.cpp")
file(GLOB _lh_lansrv_sources CONFIGURE_DEPENDS "${_lh_app20}/lansrv/src/*.cpp")
list(FILTER _lh_lansrv_sources EXCLUDE REGEX "/main_lansrv\\.cpp$")
add_library(lh_zstd STATIC "${_lh_app20}/third_party/zstd/zstd.c")
target_include_directories(lh_zstd PUBLIC "${_lh_app20}/third_party/zstd")
target_compile_options(lh_zstd PRIVATE -w)
target_link_libraries(lh_zstd PRIVATE Threads::Threads)
# [3.5 LDN-KART] (C35-4) the lobby's spectator client (spect/) is part of app/'s link since SEY-8: without it test_ldn and
# test_lan_host_switch did not link
file(GLOB _lh_spect_sources CONFIGURE_DEPENDS "${_lh_app20}/spect/*.cpp")
add_library(lh_app STATIC ${_lh_app_sources} ${_lh_spect_sources})
target_include_directories(lh_app PUBLIC "${_lh_app20}")
target_link_libraries(lh_app PUBLIC Threads::Threads PRIVATE lh_zstd)
set_target_properties(lh_app PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)   # as app20's build
add_library(lh_lansrv STATIC ${_lh_lansrv_sources}
  "${_lh_app20}/../wp2/net_src/wm_net_codec.cpp"
  "${_lh_app20}/../wp2/net_src/wm_net_crypto.cpp"
  "${_lh_app20}/voice/wire.cpp"
  "${_lh_app20}/voice/crypto.cpp")
target_include_directories(lh_lansrv PUBLIC "${_lh_app20}/lansrv/src" "${_lh_app20}/../wp2/net_src" "${_lh_app20}")
target_compile_definitions(lh_lansrv PRIVATE NDS_WMNET_PORTABLE_CRYPTO=1)   # the Switch's crypto backend
target_compile_options(lh_lansrv PRIVATE -ffp-contract=off -fno-fast-math)
set_target_properties(lh_lansrv PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(lh_lansrv PUBLIC lh_app Threads::Threads)
add_executable(test_lan_host_switch
  test_lan_host_switch.cpp
  ../lan_host_switch.cpp
  "${_lh_app20}/tests/app_tests/main.cpp")
target_include_directories(test_lan_host_switch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${_lh_app20}"
  "${_lh_app20}/tests/app_tests")
target_compile_options(test_lan_host_switch PRIVATE -Wall -Wextra)
set_target_properties(test_lan_host_switch PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(test_lan_host_switch PRIVATE lh_lansrv lh_app Threads::Threads)
add_test(NAME lan_host_switch_test COMMAND test_lan_host_switch lanhost_)

# [v3.1 LDN-5] (docs/v31/w1_LDN5.md): the Switch's LDN layer (ldn/, NRO token "ldnlan") with a fake ldn:u: the advert, the
# LCID policy, the link (create, scan, connect, disconnect, host loss, host sleep, timeouts, ldnExit and Wi-Fi), discovery,
# the lobby client wrapper, the relay child in LDN mode and two AppMachines as Switches. Ports: LDN_TEST_PORT (29740) .. +1.
file(GLOB _ldn_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../ldn/*.cpp")
list(FILTER _ldn_sources EXCLUDE REGEX "/ldn_nx\\.cpp$")   # the libnx backend: the console only
add_executable(test_ldn
  test_ldn.cpp
  ${_ldn_sources}
  ../lan_host_switch.cpp
  ../sw2d_perf.cpp
  ../auto_sleep_owner.cpp   # [v3.1 SWSLEEP] case 9: the link's hold on the one auto-sleep owner
  "${_lh_app20}/tests/app_tests/main.cpp")
target_include_directories(test_ldn PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${_lh_app20}" "${_lh_app20}/tests/app_tests")
target_compile_options(test_ldn PRIVATE -Wall -Wextra)
set_target_properties(test_ldn PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(test_ldn PRIVATE lh_lansrv lh_app Threads::Threads)
# [v3.1 LDN-7T] ruling 139: the shipped BLT2_SWITCH_LDN default, read from the option() line of ../CMakeLists.txt (the
# selector on every NRO name, opening on Wi-Fi; test case ldn_ui_ruling139_texts_and_default; ../sw2d_perf.cpp: the tokens)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt" _ldn_cm_src)
set(_ldn_default "")
if(_ldn_cm_src MATCHES "\noption\\(BLT2_SWITCH_LDN [^\n]* (ON|OFF)\\)\n")
  set(_ldn_default "${CMAKE_MATCH_1}")
endif()
if(_ldn_default STREQUAL "")
  message(FATAL_ERROR "test_ldn: no option(BLT2_SWITCH_LDN ... ON|OFF) line in ../CMakeLists.txt")
endif()
target_compile_definitions(test_ldn PRIVATE BLT2_TEST_LDN_DEFAULT=$<BOOL:${_ldn_default}>)
message(STATUS "test_ldn: shipped default BLT2_SWITCH_LDN=${_ldn_default}")
add_test(NAME ldn_test COMMAND test_ldn ldn_)

# Console C3 fix (docs/V3_LANHOST.md §11): the Switch's BSD socket buffer pool (socket_pool.h) against the sockets a
# LAN-hosted match holds; calibrated on C3 (no TCP socket left after the relay link) and C2 (one left). The pre-fix pool
# fails the 8-player check, the app's passes; the relay socket's 1 MiB + 1 MiB is read from wm_net.cpp (frozen).
add_executable(test_socket_pool
  test_socket_pool.cpp
  ../socket_pool.cpp
)
target_include_directories(test_socket_pool PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_socket_pool PRIVATE
  BLT2_WM_NET_CPP="${CMAKE_CURRENT_SOURCE_DIR}/../../../../wp2/net_src/wm_net.cpp")
target_compile_options(test_socket_pool PRIVATE -Wall -Wextra)
add_test(NAME socket_pool_test COMMAND test_socket_pool)

# [v3.1 SW-1200] (docs/V31_SW1200.md): the 2D worker count and the play clock policy (sw1200_policy.*: owner rulings
# 96/97, Standart/CRT 1224, HQx/xBRZ 1428, docked 1785), the filter check's clock, the fallback ladder 1224 -> 1428 ->
# 1785 over the filters' 59.5 rule (present/filter_guard.*) with GOV-2's own cost, save hold and start settle,
# ClockHold::set_target and cpu-step snapping on the host stub, the perf CSV's session tag and clk_mhz column.
add_executable(test_sw1200_policy
  test_sw1200_policy.cpp
  ../sw1200_policy.cpp
  ../clock_hold.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_sw1200_policy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_sw1200_policy PRIVATE -Wall -Wextra)
add_test(NAME sw1200_policy_test COMMAND test_sw1200_policy)

# [v3.1 SW-1200] GOV-2: the governor replayed over the console room run of 5 Nov 2026 (fixtures/sw1200_gov2: frame
# timings only, made by sw1200/tools/gov2_fixtures.py) and synthetic series
add_executable(test_sw1200_gov2_replay
  test_sw1200_gov2_replay.cpp
  ../sw1200_policy.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_sw1200_gov2_replay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_sw1200_gov2_replay PRIVATE -Wall -Wextra)
add_test(NAME sw1200_gov2_replay_test COMMAND test_sw1200_gov2_replay "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/sw1200_gov2")

# [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98): the GPU clock for HQx / xBRZ in the hand -- the knob
# tokens (gpu768 / gpu921 / nogpu), the policy table and the check's GPU clock (gpu_policy.*), ClockHold's 921.6 MHz cap,
# step snapping, restore clock and battery gate, the GPU hold on the host stub (clock_hold.cpp), a run walked frame by frame
# as main_switch.cpp applies it, and the clocks at the end of the check's verdict and the watchdog lines (display_mode.cpp)
add_executable(test_gpu_policy
  test_gpu_policy.cpp
  ../gpu_policy.cpp
  ../clock_hold.cpp
  ../sw1200_policy.cpp
  ../display_mode.cpp
  ../filter_check.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_gpu_policy PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_gpu_policy PRIVATE -Wall -Wextra)
add_test(NAME gpu_policy_test COMMAND test_gpu_policy)
# [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md): the filter passes from the NRO tokens (xbrz_tune.h: lut + sync by default,
# xbrz31, the add tokens, hqxsync)
add_executable(test_xbrz_tune
  test_xbrz_tune.cpp
  ../xbrz_tune.cpp
  ../sw2d_perf.cpp
)
target_include_directories(test_xbrz_tune PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_options(test_xbrz_tune PRIVATE -Wall -Wextra)
add_test(NAME xbrz_tune_test COMMAND test_xbrz_tune)
# [v3.1 SWBOOT] (docs/v31/w1_SWBOOT.md): the room -> match helpers -- the ROM cache (background fill, stamp check,
# release), the SHA-1 memo against the frozen gba::sha1 (wp2/net_src/sha1.cpp, compiled read-only), the blt2rom device's
# file functions under read_file's pattern, the boot draw throttle (heartbeat window), the log lines, the zero window's
# timeline. The newlib devoptab and the link wrap are Switch-only.
add_executable(test_swboot
  test_swboot.cpp
  ../swboot.cpp
  ../session_zero_alloc.cpp
  "${CMAKE_CURRENT_SOURCE_DIR}/../../../../wp2/net_src/sha1.cpp"
)
target_include_directories(test_swboot PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../../../wp2/net_src")
target_compile_definitions(test_swboot PRIVATE BLT2_SWBOOT_SHA1=1)
target_compile_options(test_swboot PRIVATE -Wall -Wextra)
target_link_libraries(test_swboot PRIVATE Threads::Threads)
add_test(NAME swboot_test COMMAND test_swboot)
# [v3.1 SWSLEEP] (docs/v31/w1_SWSLEEP.md): the one auto-sleep owner (auto_sleep_owner.*) against a fake applet: the room's
# and the LDN link's holds in both orders, the value before (on, already disabled, unreadable), every exit path, two
# threads, the room rule over the app's screens and a frame walk as main_switch.cpp drives it
add_executable(test_auto_sleep
  test_auto_sleep.cpp
  ../auto_sleep_owner.cpp
)
target_include_directories(test_auto_sleep PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_auto_sleep PRIVATE -Wall -Wextra)
target_link_libraries(test_auto_sleep PRIVATE Threads::Threads)
add_test(NAME auto_sleep_test COMMAND test_auto_sleep)
# [v3.1 SWFREEZE] (docs/v31/w1_SWFREEZE.md): SDL's audio thread priority (sdl_thread_prio.h): the mapping, the link wrap in
# ../CMakeLists.txt, wp2 0005's worker priority it outranks, and the Parti Modu quit freeze replayed in a model of devkitPro
# SDL 2.28.5's PlayDevice and the Horizon scheduler (stuck with the port's 0x3B, never with this build's 0x2B)
add_executable(test_sdl_audio_prio
  test_sdl_audio_prio.cpp
  ../sdl_thread_prio.cpp
)
target_include_directories(test_sdl_audio_prio PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_sdl_audio_prio PRIVATE
  BLT2_TEST_SWITCH_CMAKELISTS="${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt"
  BLT2_TEST_PATCH_0005="${CMAKE_CURRENT_SOURCE_DIR}/../../../../wp2/patches/0005-soft2d-threaded.patch"
  BLT2_TEST_EMU_PRIO_CPP="${CMAKE_CURRENT_SOURCE_DIR}/../../../session/emu_thread_prio.cpp")
target_compile_options(test_sdl_audio_prio PRIVATE -Wall -Wextra)
add_test(NAME sdl_audio_prio_test COMMAND test_sdl_audio_prio)
# [3.5 SW-FREEZE2] (sdl_audio_guard.h): the quit never waits for the audio thread without a bound: the poll and the bounded
# close against models of a live thread, a wedged one (the 10 Nov stall) and a close that hangs; the dead state; the perf
# CSV's audio columns (the CPU meter)
add_executable(test_sdl_audio_guard
  test_sdl_audio_guard.cpp
  ../sdl_audio_guard.cpp
  ../sw2d_perf.cpp
)
target_include_directories(test_sdl_audio_guard PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_sdl_audio_guard PRIVATE
  BLT2_TEST_SWITCH_CMAKELISTS="${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt")
target_compile_options(test_sdl_audio_guard PRIVATE -Wall -Wextra)
add_test(NAME sdl_audio_guard_test COMMAND test_sdl_audio_guard)

# [3.5 CILA-SWPERF] (docs/v35/CILA-SWPERF.md): F12 clock contention (clock_hold.h ReapplyChurn), SR-1 / SR-2 / GPU-CSV (the perf
# CSV's session columns and session_numbers), SR-3 (ClockGovernor::room_slow_s)
add_executable(test_cila_swperf
  test_cila_swperf.cpp
  ../sw1200_policy.cpp
  ../clock_hold.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_cila_swperf PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_cila_swperf PRIVATE -Wall -Wextra)
add_test(NAME cila_swperf_test COMMAND test_cila_swperf)

# [3.5 CILA-SWPERF REL30-SPIKE] the shipped NRO has the console spike compiled out: the header's no-op stubs (lansrv_spike.cpp
# is not linked), the option's shipped default read from ../CMakeLists.txt (OFF) and the token gate in main_switch.cpp
add_executable(test_lansrv_spike_off test_lansrv_spike_off.cpp)
target_include_directories(test_lansrv_spike_off PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_lansrv_spike_off PRIVATE
  BLT2_TEST_SWITCH_CMAKELISTS="${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt"
  BLT2_TEST_MAIN_SWITCH="${CMAKE_CURRENT_SOURCE_DIR}/../main_switch.cpp")
target_compile_options(test_lansrv_spike_off PRIVATE -Wall -Wextra)
add_test(NAME lansrv_spike_off_test COMMAND test_lansrv_spike_off)

# [3.5 CILA-SWNET] host_small.h (the '-' hold origin W9 V2, the pad open retry W9 V3, the menu-sound reopen B1-1) and the wiring of
# it in main_switch.cpp (read as text); the Switch forks' drift guard (F10, tools/fork_drift.sh)
add_executable(test_cila_swnet test_cila_swnet.cpp)
target_include_directories(test_cila_swnet PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_cila_swnet PRIVATE BLT2_TEST_MAIN_SWITCH="${CMAKE_CURRENT_SOURCE_DIR}/../main_switch.cpp")
target_compile_options(test_cila_swnet PRIVATE -Wall -Wextra)
add_test(NAME cila_swnet_test COMMAND test_cila_swnet)
find_program(BLT2_BASH_FORKS bash)
if(BLT2_BASH_FORKS)
  add_test(NAME switch_fork_drift COMMAND ${BLT2_BASH_FORKS} ${CMAKE_CURRENT_SOURCE_DIR}/../tools/fork_drift.sh --check)
endif()
find_program(BLT2_PYTHON_FWD python3)
if(BLT2_PYTHON_FWD)
  # [3.5 F18] the forwarder NACP's CrashReport option leaves the shipped bytes alone (no keys, no network)
  add_test(NAME fwd_nacp COMMAND ${BLT2_PYTHON_FWD} -I ${CMAKE_CURRENT_SOURCE_DIR}/fwd_nacp_test.py)
endif()

# [3.5 SEY-10] (docs/v35/SEY-10.md): the Switch host's spectator pieces: the backlog guard (spect_switch.*), what the cap
# costs in memory (a deque of session::ReplaySet as spect_link.cpp keeps it), and the play clock of a spectator's catch-up
# (sw1200_policy.* catching_up). spectator_link_start comes from the desk's real session library.
add_executable(test_spect_switch
  test_spect_switch.cpp
  ../spect_switch.cpp
  ../sw1200_policy.cpp
  ../sw2d_perf.cpp
  ../../../present/filter_guard.cpp
)
target_include_directories(test_spect_switch PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/.." "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
target_compile_options(test_spect_switch PRIVATE -Wall -Wextra)
add_test(NAME spect_switch_test COMMAND test_spect_switch)
# [3.7 X-KONSOL H-118] the system's controller screen beside a room's game (controller_screen.h)
add_executable(test_controller_screen test_controller_screen.cpp ../controller_screen.cpp)
target_include_directories(test_controller_screen PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(test_controller_screen PRIVATE BLT2_TEST_SWITCH_CMAKELISTS="${CMAKE_CURRENT_SOURCE_DIR}/../CMakeLists.txt")
target_compile_options(test_controller_screen PRIVATE -Wall -Wextra)
target_link_libraries(test_controller_screen PRIVATE Threads::Threads)
add_test(NAME controller_screen_test COMMAND test_controller_screen)
