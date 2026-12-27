# app20 -- the U3 single-program app (docs/U3_PLAN.md). Desktop build today (macOS, Linux/cloud); written so
# that mingw (track D) and devkitA64 (Switch, track D) can be added without restructuring: every target
# below is plain static-library / executable CMake with no platform branches except SDL2 discovery.
#
#   cmake -S app20 -B build-app20-mac -DCMAKE_BUILD_TYPE=Release
#   cmake --build build-app20-mac -j8 --target ui_host app_tests
#   ctest --test-dir build-app20-mac --output-on-failure
#
# Targets and layer rules (also in README.md and enforced by tools/check_layers.sh):
#   blt2_imgui      Dear ImGui v1.92.9b core (third_party/imgui). No backends, no SDL.
#   blt2_imgui_sdl  the two backends imgui_impl_sdl2 + imgui_impl_sdlrenderer2. Used by host/ and ui_host ONLY.
#                   BLT2_RENDERER=gl adds imgui_impl_opengl3 (host/, ui_host) and BLT2_RENDERER_GL=1 for its users.
#   blt2_glapi      BLT2_RENDERER=gl only: session/gl_api.cpp, app20's GL entry points + the readback helper.
#   blt2_ui         ui/ (+ blt2_imgui). Include dirs deliberately contain no SDL, libnx or emulator path.
#   blt2_app        app/ (no UI, no emulator, no SDL).
#   ui_host         tests/ui_host: SDL2 window + SDL_Renderer + backends + placeholder DS frame.
#   app_tests       tests/app_tests: tiny runner, no network.
#   blt2            the real app (BLT2_BUILD_APP=ON, track A, owner's Mac only): cmake/blt2_app.cmake
cmake_minimum_required(VERSION 3.16)
project(blt2_app20 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

option(BLT2_BUILD_UI_HOST "Build tests/ui_host (needs SDL2)" ON)
option(BLT2_BUILD_TESTS "Build and register app_tests" ON)
option(BLT2_CHECK_LAYERS "Run tools/check_layers.sh as part of the build (needs bash)" ON)
option(BLT2_WERROR "Treat warnings in app20's own code as errors" OFF)
option(BLT2_BUILD_APP
       "Build the real app 'blt2' (track A). OFF by default: session/ needs the frozen wp2 inputs and the \
Nintendo-derived net_src files (wm_hle.*, wm_ds_hle.cpp) that are not in the cloud repo." OFF)
# Network-identity scope (PLAN 8.1 ruling 37 = option R). OFF: ui/, assets/ and the vendored ImGui are NOT part of
# the identity (read-only UI; a cosmetic fix does not force every player to update). ON = option F (hash
# everything). Track A wires this into the real identity script, see cmake/blt2_identity_scope.cmake.
option(BLT2_IDENTITY_UI "Identity option F: include ui/, assets/ and third_party/imgui in the identity" OFF)

# Release channel (Canlı 2.0): "test" (default) = the TEST app of the 2.0 line (name "... TEST", bundle id
# com.bomberman.lt2.test, data folder "Bomberman Land Touch 2 TEST", lobby port 26790, TEST pill); "live" = Canlı 2.0
# (name "Bomberman Land Touch! 2", bundle id com.bomberman.lt2.launcher, data folder "Bomberman Land Touch 2" = the 1.0 app's,
# port 26700, no TEST marks). A compile definition only (see app/app_api.h): no hashed source differs between the
# channels, so the network identity is the same.
# SW-2D S2 (docs/SW2D_DESIGN.md 5, docs/SW2D_S1.md): the renderer of the DS screens. "soft" (the default until S5) = the
# melonDS software renderer, CPU pixels into an SDL_Renderer texture: every target builds exactly as before. "gl" = the
# S1 GL 2D renderer (wp2/patches-gl on the separate core tree melonDS-2.0-gl, tools/repo/fetch_core.sh --gl) with soft
# 3D; one SDL OpenGL 3.3 core window + context, current on the main thread and shared by the core and the presenter;
# imgui_impl_opengl3 instead of imgui_impl_sdlrenderer2; the DS screens drawn straight from the core's output texture
# array; pixels read back (session/gl_readback.h) only for hashes, the debug "framebuffer" command and screenshots.
# The renderer is in the network identity (guest part renderer=gl, static part + wp2/patches-gl): a soft and a gl
# station never share a room. Tests: the same ctest in both modes; GL tests need a real video driver (hidden windows,
# never focused: SDL_VIDEODRIVER=dummy is replaced by the GL host and ui_host).
set(BLT2_RENDERER "soft" CACHE STRING "DS screen renderer: soft | gl")
set_property(CACHE BLT2_RENDERER PROPERTY STRINGS soft gl)
if(NOT BLT2_RENDERER MATCHES "^(soft|gl)$")
  message(FATAL_ERROR "BLT2_RENDERER must be soft or gl (got '${BLT2_RENDERER}')")
endif()
message(STATUS "app20: DS renderer ${BLT2_RENDERER}")

set(BLT2_CHANNEL "test" CACHE STRING "release channel: test | live")
set_property(CACHE BLT2_CHANNEL PROPERTY STRINGS test live)
if(NOT BLT2_CHANNEL MATCHES "^(test|live)$")
  message(FATAL_ERROR "BLT2_CHANNEL must be test or live (got '${BLT2_CHANNEL}')")
endif()
add_library(blt2_channel INTERFACE)
if(BLT2_CHANNEL STREQUAL "live")
  target_compile_definitions(blt2_channel INTERFACE BLT2_CHANNEL_LIVE=1)
endif()
message(STATUS "app20: release channel ${BLT2_CHANNEL}")
# [v3-pub] the public (v3) channel, ACIK_ISLER V3-PUB / PLAN 8.1 rulings 48 and 57: no ROM in the package; the first run
# opens "Kurulum", where the player points to their own ROM (the European image, SHA-1). [E-FREEBIOS] ruling 283: every
# build runs the built-in FreeBIOS with the generated firmware (one room class); no BIOS is asked for. OFF (default) = the
# 2.x friend package flow (rom/ in the package). A compile definition only: app_tests and ui_host exercise the Kurulum in both builds
# (AppConfig::v3_setup / the ui_host states).
option(BLT2_V3_SETUP "v3 public channel: first-run Kurulum (own ROM; built-in FreeBIOS, generated firmware)" OFF)
if(BLT2_V3_SETUP)
  target_compile_definitions(blt2_channel INTERFACE BLT2_V3_SETUP=1)
endif()
message(STATUS "app20: v3 Kurulum ${BLT2_V3_SETUP}")

# ---------------------------------------------------------------------------------------------------------
# warnings for app20's own code (not for third_party)
add_library(blt2_warnings INTERFACE)
if(MSVC)
  target_compile_options(blt2_warnings INTERFACE /W4)
  if(BLT2_WERROR)
    target_compile_options(blt2_warnings INTERFACE /WX)
  endif()
else()
  target_compile_options(blt2_warnings INTERFACE -Wall -Wextra)
  if(BLT2_WERROR)
    target_compile_options(blt2_warnings INTERFACE -Werror)
  endif()
endif()

# ---------------------------------------------------------------------------------------------------------
# Dear ImGui (vendored, pinned: third_party/imgui/PIN.txt)
set(BLT2_IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
add_library(blt2_imgui STATIC
  ${BLT2_IMGUI_DIR}/imgui.cpp
  ${BLT2_IMGUI_DIR}/imgui_draw.cpp
  ${BLT2_IMGUI_DIR}/imgui_tables.cpp
  ${BLT2_IMGUI_DIR}/imgui_widgets.cpp)
target_include_directories(blt2_imgui PUBLIC ${BLT2_IMGUI_DIR})
# PUBLIC so every translation unit that includes imgui.h sees the same configuration.
target_compile_definitions(blt2_imgui PUBLIC
  IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS
  IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)   # no fork/exec/popen on the consoles

# ---------------------------------------------------------------------------------------------------------
# SDL2: only host/ and ui_host use it. Missing SDL2 just skips ui_host (cloud agents can still build ui + app).
set(BLT2_HAVE_SDL2 OFF)
find_package(SDL2 CONFIG QUIET)
if(TARGET SDL2::SDL2)
  add_library(blt2_sdl2 INTERFACE)
  if(WIN32 AND TARGET SDL2::SDL2main)
    target_link_libraries(blt2_sdl2 INTERFACE SDL2::SDL2main)
  endif()
  target_link_libraries(blt2_sdl2 INTERFACE SDL2::SDL2)
  set(BLT2_HAVE_SDL2 ON)
else()
  find_package(PkgConfig QUIET)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(SDL2PC QUIET IMPORTED_TARGET sdl2)
  endif()
  if(TARGET PkgConfig::SDL2PC)
    add_library(blt2_sdl2 INTERFACE)
    target_link_libraries(blt2_sdl2 INTERFACE PkgConfig::SDL2PC)
    set(BLT2_HAVE_SDL2 ON)
  endif()
endif()
if(BLT2_HAVE_SDL2)
  # SW-2D S2 / [v3-upscale]: the GL backend (own embedded loader) next to the SDL_Renderer one, and the GL entry points of
  # app20's own code (blt2_glapi), in EVERY build: a gl build draws everything with GL (BLT2_RENDERER_GL, the switch
  # every GL-renderer source tests); a soft build uses them only in the GL present mode of the display filters
  # (BLT2_PRESENT_GL; host/desktop/sdl_host.h). replay_ui and ui_host keep the SDL_Renderer.
  add_library(blt2_imgui_sdl STATIC
    ${BLT2_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
    ${BLT2_IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp
    ${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
  target_link_libraries(blt2_imgui_sdl PUBLIC blt2_imgui blt2_sdl2 ${CMAKE_DL_LIBS})
  add_library(blt2_glapi STATIC ${CMAKE_CURRENT_SOURCE_DIR}/session/gl_api.cpp)
  target_include_directories(blt2_glapi PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(blt2_glapi PUBLIC blt2_sdl2 PRIVATE blt2_warnings)
  target_compile_definitions(blt2_glapi PUBLIC BLT2_PRESENT_GL=1)
  if(BLT2_RENDERER STREQUAL "gl")
    target_compile_definitions(blt2_imgui_sdl PUBLIC BLT2_RENDERER_GL=1)
    target_compile_definitions(blt2_glapi PUBLIC BLT2_RENDERER_GL=1)
  endif()
  target_link_libraries(blt2_imgui_sdl PUBLIC blt2_glapi)
  # [v3-upscale] present/: the display filters' GPU passes and the 59.5 FPS check / watchdog (docs/V3_UPSCALE.md)
  file(GLOB BLT2_PRESENT_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/present/*.cpp)
  add_library(blt2_present STATIC ${BLT2_PRESENT_SOURCES})
  target_include_directories(blt2_present PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(blt2_present PUBLIC blt2_glapi blt2_sdl2 PRIVATE blt2_warnings)
else()
  message(STATUS "app20: SDL2 not found -> ui_host and the backends are skipped (install libsdl2-dev / brew install sdl2)")
endif()

# ---------------------------------------------------------------------------------------------------------
# blt2_ui: ui/ + ImGui core. Include dirs: app20/ (for "ui/...") and the ImGui core. No SDL, libnx or
# emulator directory is ever added here -- an `#include <SDL.h>` in ui/ does not compile; the cross-layer
# includes that would still resolve by path are caught by tools/check_layers.sh.
file(GLOB_RECURSE BLT2_UI_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/ui/*.cpp)
add_library(blt2_ui STATIC ${BLT2_UI_SOURCES})
target_include_directories(blt2_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(blt2_ui PUBLIC blt2_imgui PRIVATE blt2_warnings)
# [3.5 SURUM-YAZI] the build number beside the version on the main screen: a header generated at configure time (outside every identity list)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_build_stamp.cmake)
blt2_build_stamp_setup(blt2_ui)

# blt2_app: app/ -- no UI, no emulator, no SDL. It sees ui/ui_input.h and session/session_api.h by path
# (headers only); it does NOT link blt2_ui or imgui.
file(GLOB_RECURSE BLT2_APP_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/app/*.cpp)
list(APPEND BLT2_APP_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/spect/lobby_spect.cpp)   # [SEY-8] the lobby's spectator lines (SEY-7)
add_library(blt2_app STATIC ${BLT2_APP_SOURCES})
target_include_directories(blt2_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(blt2_app PUBLIC blt2_channel PRIVATE blt2_warnings)
find_package(Threads QUIET)
if(TARGET Threads::Threads)
  target_link_libraries(blt2_app PUBLIC Threads::Threads)
endif()

if(BLT2_CHECK_LAYERS)
  find_program(BLT2_BASH bash)
  if(BLT2_BASH)
    add_custom_target(blt2_check_layers
      COMMAND ${BLT2_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_layers.sh
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
      COMMENT "app20: layer include rules" VERBATIM)
    add_dependencies(blt2_ui blt2_check_layers)
    add_dependencies(blt2_app blt2_check_layers)
  else()
    message(STATUS "app20: bash not found -> tools/check_layers.sh not wired into the build (run it by hand)")
  endif()
endif()

# ---------------------------------------------------------------------------------------------------------
# identity manifest (option R / F hook for track A)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_identity_scope.cmake)
blt2_write_identity_manifest()

# ---------------------------------------------------------------------------------------------------------
enable_testing()

if(BLT2_BUILD_UI_HOST AND BLT2_HAVE_SDL2)
  file(GLOB BLT2_UI_HOST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/*.cpp)
  add_executable(ui_host ${BLT2_UI_HOST_SOURCES})
  target_link_libraries(ui_host PRIVATE blt2_ui blt2_imgui_sdl blt2_warnings)
  if(BLT2_RENDERER STREQUAL "gl")
    target_sources(ui_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/gl_present.cpp)   # SW-2D S2: the host's DS presenter
  endif()
  # [3.5 SONAN-DAR REV-DAR-A] --real-input: the host's own finger / mouse routers in front of ui_host's ImGui (tests/ui_host/real_input.*)
  target_sources(ui_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/input_router.cpp ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/touch_pad_input.cpp)
  target_compile_definitions(ui_host PRIVATE BLT2_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
                                             BLT2_STATES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/states")
  # headless smoke: dummy video driver + software renderer, writes a PNG
  add_test(NAME ui_host_shot
           COMMAND ui_host --headless --state home --ds --shot ${CMAKE_BINARY_DIR}/shot_home.png)
  set_tests_properties(ui_host_shot PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # track B (additive): every JSON state loads and draws; the pad-only walk through every board and back
  add_test(NAME ui_host_states
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_states.sh $<TARGET_FILE:ui_host>)
  add_test(NAME ui_host_pad_walk
           COMMAND ui_host --headless --quiet --state home --size 1280x720
                   --pad-script ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/pad_walk.txt)
  add_test(NAME ui_host_pad_problem
           COMMAND ui_host --headless --quiet --state home_problem --pad "expect home,b,expect_action problem_dismiss")
  # track D (additive): the BIOS card by pad: A = Klasörü aç, right + A = Tekrar kontrol et, B closes it
  add_test(NAME ui_host_pad_bios
           COMMAND ui_host --headless --quiet --state home_bios_missing
                   --pad "expect home,a,expect_action problem_fix,right,a,expect_action bios_recheck,b,expect_action problem_dismiss")
  set_tests_properties(ui_host_states ui_host_pad_walk ui_host_pad_problem ui_host_pad_bios PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [3.7 T-CILA5] UIHOST-STATES-TIMEOUT: check_states.sh draws every JSON state (several hundred) and outgrows ctest's 1500 s default
  set_tests_properties(ui_host_states PROPERTIES TIMEOUT 5400)
  # [PARTY-MOB] ruling 175 (was AND-OS rulings s24, s49): Android's Ana ekran has the three cards again; the first card (default focus) is
  # Parti Modu (state 1), as on the desktop. A phone portrait and a landscape size draw the same three cards.
  add_test(NAME ui_host_pad_home_android_three_cards
           COMMAND ui_host --headless --quiet --platform android --state home --size 360x800
                   --pad "expect home,a,expect_action navigate=1,expect_no_action navigate=2")
  add_test(NAME ui_host_pad_home_android_landscape
           COMMAND ui_host --headless --quiet --platform android --state home --size 800x360
                   --pad "expect home,a,expect_action navigate=1,expect_no_action navigate=2")
  # [IOS-OS] the iOS kind draws the same three cards (ruling 173: Parti Modu and single player); an iPhone portrait and an iPad landscape size
  add_test(NAME ui_host_pad_home_ios_three_cards
           COMMAND ui_host --headless --quiet --platform ios --state home --size 393x852
                   --pad "expect home,a,expect_action navigate=1,expect_no_action navigate=2")
  add_test(NAME ui_host_pad_home_ios_ipad_landscape
           COMMAND ui_host --headless --quiet --platform ios --state home --size 1180x820
                   --pad "expect home,a,expect_action navigate=1,expect_no_action navigate=2")
  add_test(NAME ui_host_pad_home_desktop_keeps_party
           COMMAND ui_host --headless --quiet --state home --pad "expect home,a,expect_action navigate=1")
  set_tests_properties(ui_host_pad_home_android_three_cards ui_host_pad_home_android_landscape ui_host_pad_home_desktop_keeps_party
                       ui_host_pad_home_ios_three_cards ui_host_pad_home_ios_ipad_landscape
                       PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [CILA2-UI] polish round 2 (docs/v31/w1_CILA2UI.md): no Kontroller in a room match's Tab menu, the statue keeps its name, the
  # 120-letter chat, the Switch's P1 without a keyboard, "Maçları kaydet" clear of its switch, the Sürüm line under a problem card,
  # the pad script's expectations, the narrow bet badges
  add_test(NAME ui_host_cila2 COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_cila2_ui.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_cila2 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [v3-r-app] PLAN 8.1 rulings 83 / 84 (docs/V3_R_APP.md task 3): push-to-talk's gate opens on every room screen, "Hep
  # açık" draws its "Mikrofon açık" mark on every one (every fixture and state file; a wide and a narrow window)
  add_test(NAME ui_host_voice_sweep COMMAND ui_host --headless --quiet --voice-sweep --size 1280x720)
  add_test(NAME ui_host_voice_sweep_narrow COMMAND ui_host --headless --quiet --voice-sweep --size 640x400)
  set_tests_properties(ui_host_voice_sweep ui_host_voice_sweep_narrow PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # task E (v2.1): the quit confirmation (Ana ekran B -> Vazgeç / B closes it with no quit; Kapat quits; none on the Switch;
  # the Tab menu row always asks), the volume on the Tab menu's Ses row and the Ayarlar slider (left/right keep the focus),
  # and a mouse click on each bar. [CILA2-UI] V3V-1: the match_menu fixture is a room match, which has no Kontroller row any
  # more (down x6 to Uygulamayı kapat); the Tab menu is 440 wide and one row shorter (the Ses bar's middle is at 600,325 since SES-TAB: the menu has two more rows, so it is taller and its rows start higher)
  add_test(NAME ui_host_pad_quit_cancel
           COMMAND ui_host --headless --quiet --state home
                   --pad "expect home,b,a,expect_no_action navigate,expect_no_action quit,b,b,expect_no_action quit,expect home,a,expect_action navigate")
  add_test(NAME ui_host_pad_quit_confirm COMMAND ui_host --headless --quiet --state home --pad "expect home,b,right,a,expect_action quit")
  add_test(NAME ui_host_pad_quit_switch
           COMMAND ui_host --headless --quiet --platform switch --state home --pad "expect home,b,right,a,expect_no_action quit,expect party")
  add_test(NAME ui_host_pad_menu_quit
           COMMAND ui_host --headless --quiet --state match_menu
                   --pad "expect match_menu,down x9,a,expect_no_action quit,b,expect_no_action menu_close,expect match_menu,a,right,a,expect_action quit")
  add_test(NAME ui_host_pad_menu_volume
           COMMAND ui_host --headless --quiet --state match_menu
                   --pad "expect match_menu,down x4,left x3,expect_action set_volume,a,expect_action set_sound,expect match_menu")
  add_test(NAME ui_host_pad_settings_slider
           COMMAND ui_host --headless --quiet --state settings
                   --pad "expect settings,down,right,down x3,left,expect_action set_volume,left,expect_action set_volume,right x2,expect_action set_volume,expect settings")
  # [PKG-CIHAZ-1, K2-1 / KI-3] 1280x720 Ayarlar: the "Ses seviyesi" slider's track is at about y 494 since SES-AYRI-1 added the Muzik (534)
  # and Efektler (574) rows under it; (560,524) hit nothing. A click on Muzik would give set_music_volume, so the test also proves the row.
  add_test(NAME ui_host_click_settings_slider COMMAND ui_host --headless --state settings --size 1280x720 --click 650,494)
  add_test(NAME ui_host_click_menu_volume COMMAND ui_host --headless --state match_menu --size 1280x720 --click 600,346)
  set_tests_properties(ui_host_click_settings_slider ui_host_click_menu_volume PROPERTIES
                       PASS_REGULAR_EXPRESSION "\\[action\\] set_volume" FAIL_REGULAR_EXPRESSION "\\[action\\] set_sound")
  set_tests_properties(ui_host_pad_quit_cancel ui_host_pad_quit_confirm ui_host_pad_quit_switch ui_host_pad_menu_quit ui_host_pad_menu_volume
                       ui_host_pad_settings_slider ui_host_click_settings_slider ui_host_click_menu_volume PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [w1-hep] VOICE-HEP-UI: the Tab voice page's "Hep açık" row shows the mode in effect (also while ZL+ZR / M holds it for this
  # session only); a click saves the opposite of that (SetVoiceAlwaysOn 0 when it shows on, 1 when it shows off)
  add_test(NAME ui_host_pad_tab_hep_on
           COMMAND ui_host --headless --quiet --state match_menu_voice_session --pad "expect match_menu,down x3,a,expect_action set_voice_always_on=0")
  add_test(NAME ui_host_pad_tab_hep_off
           COMMAND ui_host --headless --quiet --state match_menu_voice_session_off --pad "expect match_menu,down x3,a,expect_action set_voice_always_on=1")
  set_tests_properties(ui_host_pad_tab_hep_on ui_host_pad_tab_hep_off PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # G06 fix F2: the Switch's Tab menu has "Uygulamayı kapat" (no Tam ekran row and, in a room match, no Kontroller row: 5 rows
  # down) and it always asks;
  # Ayarlar's button is reached by pad (Gelişmiş, then down), quits directly outside a match and asks when opened from
  # the Tab menu (Vazgeç has the focus, right + A = Kapat). The Switch host maps Quit to the platform exit.
  # [v3-upscale] Ayarlar: right from the FPS row's last cell goes to Kontroller (the one-line rows' right link), so
  # the walk is right x2 (FPS Açık, Kontroller), down x2 (Gelişmiş, Uygulamayı kapat).
  # [W5-CILAUI] SET-NAME-NAV: "Geri" now goes down to the name field first (position-based pad navigation, widgets.h
  # nav_grid_begin), so the Switch walk is down (name), right x5 (the four filter cells, then Kontroller), down x2.
  # [3.7 T-CILA4] H-394: since 3.6 TURBO-AYAR the "Turbo bomba" switch row sits under the Kontroller button, so the walk is down x3
  # (Turbo bomba, Gelişmiş, Uygulamayı kapat) and the button's middle at 1280x720 moved from y 514 to 605.
  add_test(NAME ui_host_pad_menu_quit_switch
           COMMAND ui_host --headless --quiet --platform switch --state match_menu
                   --pad "expect match_menu,down x8,a,expect_no_action quit,b,expect_no_action menu_close,expect match_menu,a,right,a,expect_action quit")
  add_test(NAME ui_host_pad_settings_quit_switch
           COMMAND ui_host --headless --quiet --platform switch --state settings
                   --pad "expect settings,down,right x5,down x3,a,expect_action quit")
  add_test(NAME ui_host_pad_settings_quit_switch_match
           COMMAND ui_host --headless --quiet --state settings_menu_switch
                   --pad "expect settings,down,right x5,down x3,a,expect_no_action quit,expect settings,right,a,expect_action quit")
  add_test(NAME ui_host_click_settings_quit_switch
           COMMAND ui_host --headless --platform switch --state settings --size 1280x720 --click 1045,605)
  # SW-A2: on the Switch's Ana ekran the host's − hold (0.6 s) opens the quit card (Vazgeç has the focus: A closes it, so
  # no card of Ana ekran opens; right + A = Kapat quits). B still does not ask there (ui_host_pad_quit_switch). The
  # desktop ignores the pulse (A opens the default card of Ana ekran).
  add_test(NAME ui_host_pad_home_quit_switch
           COMMAND ui_host --headless --quiet --platform switch --state home
                   --pad "expect home,minus_hold,expect home,a,expect_no_action navigate,expect home,minus_hold,right,a,expect_action quit")
  add_test(NAME ui_host_pad_home_quit_desktop_ignores_pulse
           COMMAND ui_host --headless --quiet --state home --pad "expect home,minus_hold,a,expect_action navigate")
  set_tests_properties(ui_host_click_settings_quit_switch PROPERTIES PASS_REGULAR_EXPRESSION "\\[action\\] quit")
  set_tests_properties(ui_host_pad_menu_quit_switch ui_host_pad_settings_quit_switch ui_host_pad_settings_quit_switch_match
                       ui_host_click_settings_quit_switch ui_host_pad_home_quit_switch
                       ui_host_pad_home_quit_desktop_ignores_pulse PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [v22-s1] V22-BGUARD: the leave card by pad -- "Hayır" has the focus (A answers 0), B answers 0, right + A answers 1
  # (Evet); the Tab menu never opens under it
  add_test(NAME ui_host_pad_leave_guard_no
           COMMAND ui_host --headless --quiet --state match_leave_guard
                   --pad "expect match,a,expect_action leave_guard_answer=0,expect_no_action menu_open,expect match")
  add_test(NAME ui_host_pad_leave_guard_back
           COMMAND ui_host --headless --quiet --state match_leave_guard_host
                   --pad "expect match,b,expect_action leave_guard_answer=0,expect_no_action leave_guard_answer=1")
  add_test(NAME ui_host_pad_leave_guard_yes
           COMMAND ui_host --headless --quiet --state match_leave_guard
                   --pad "expect match,right,a,expect_action leave_guard_answer=1")
  add_test(NAME ui_host_click_leave_guard_yes COMMAND ui_host --headless --state match_leave_guard --size 1280x720 --click 800,400)
  # [v22-polish-1] V-2: the keyboard's DS keys (Kontroller's P1 rows; the app's default A = Z, B = X, the ui_host
  # fixture binds A = X, B = Z) answer the card as the pad's A / B do: B = Hayır, A = the focused button
  add_test(NAME ui_host_key_leave_guard
           COMMAND ui_host --headless --quiet --state match_leave_guard
                   --pad "expect match,key_z,expect_action leave_guard_answer=0,expect_no_action leave_guard_answer=1")
  add_test(NAME ui_host_key_leave_guard_no
           COMMAND ui_host --headless --quiet --state match_leave_guard
                   --pad "expect match,key_x,expect_action leave_guard_answer=0,expect_no_action leave_guard_answer=1")
  add_test(NAME ui_host_key_leave_guard_yes
           COMMAND ui_host --headless --quiet --state match_leave_guard --pad "expect match,right,key_x,expect_action leave_guard_answer=1")
  # [v22-party] the Parti board's "Odaya katıl / Oda kur" (left of BAŞLAT) opens the LAN / İnternet choice; B closes it
  add_test(NAME ui_host_pad_party_room_lan
           COMMAND ui_host --headless --quiet --state party_online
                   --pad "expect party,left,a,expect_no_action party_to_room,a,expect_action party_to_room=0")
  add_test(NAME ui_host_pad_party_room_inet
           COMMAND ui_host --headless --quiet --state party_online
                   --pad "expect party,left,a,right,a,expect_action party_to_room=1")
  add_test(NAME ui_host_pad_party_room_b_closes
           COMMAND ui_host --headless --quiet --state party_online
                   --pad "expect party,left,a,b,expect_no_action back,a,expect_no_action party_start,expect_no_action party_to_room,a,expect_action party_to_room=0")
  set_tests_properties(ui_host_click_leave_guard_yes PROPERTIES
                       PASS_REGULAR_EXPRESSION "\\[action\\] leave_guard_answer text='' text2='' index=-1 value=1")
  set_tests_properties(ui_host_pad_party_room_lan ui_host_pad_party_room_inet ui_host_pad_party_room_b_closes PROPERTIES
                       ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  set_tests_properties(ui_host_pad_leave_guard_no ui_host_pad_leave_guard_back ui_host_pad_leave_guard_yes ui_host_click_leave_guard_yes
                       ui_host_key_leave_guard ui_host_key_leave_guard_no ui_host_key_leave_guard_yes
                       PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [v22-replay] Ana ekran's "Tekrarlar" pill opens the board, B returns; the first row's Oynat; the bar's B = Çık;
  # the Tab menu's "Tekrarı kaydet"
  add_test(NAME ui_host_pad_replays_home
           COMMAND ui_host --headless --quiet --state home --size 1280x720 --pad "expect home,up,a,expect replays,b,expect home")
  add_test(NAME ui_host_pad_replays_play
           COMMAND ui_host --headless --quiet --state replays --size 1280x720 --pad "expect replays,a,expect_action replay_play")
  # [h265] "Videoya çevir": drawn only when the host can encode (can_export); the pad reaches it (Oynat > Kaydet > Videoya çevir),
  # the card's B = İptal while it runs and Tamam afterwards, A on Tamam closes it
  # [3.5 VIDEO-CERCEVE] it opens the dialog first (Başla has the focus; the last choice, default xBRZ + Çerçeveli = 0x111 = 273)
  add_test(NAME ui_host_pad_replays_video
           COMMAND ui_host --headless --quiet --state replays_video --size 1280x720
                   --pad "expect replays,right,right,a,wait 2,expect_bahis_text Videoya çevir,expect_no_action replay_export,a,expect_action replay_export=273,wait 2,expect_no_bahis_text Videoya çevir")
  add_test(NAME ui_host_pad_replays_no_video
           COMMAND ui_host --headless --quiet --state replays --size 1280x720
                   --pad "expect replays,right,right,a,expect_no_action replay_export")
  add_test(NAME ui_host_pad_video_running_cancel
           COMMAND ui_host --headless --quiet --state replays_video_running --size 1280x720 --pad "expect replays,b,expect_action replay_export_cancel")
  add_test(NAME ui_host_pad_video_done_close
           COMMAND ui_host --headless --quiet --state replays_video_done --size 1280x720 --pad "expect replays,a,expect_action replay_export_close")
  add_test(NAME ui_host_pad_video_failed_close
           COMMAND ui_host --headless --quiet --state replays_video_failed --size 1280x720 --pad "expect replays,b,expect_action replay_export_close")
  # [3.5 VIDEO-CERCEVE] the dialog: pad (Yok, then CRT, Başla = 0x102), B and Esc and İptal close it (the focus goes back to
  # that row's "Videoya çevir"), mouse / touch on every control (HQx + Yok = 0x103), the remembered choice (CRT + Yok = 0x102),
  # and no dialog where there is no "Videoya çevir": the phone layouts (Android, iOS) and a console (can_export false)
  add_test(NAME ui_host_pad_video_dialog_choice   # [3.7 P-VIDEO2] one row more on the way: «Kalite»
           COMMAND ui_host --headless --quiet --state replays_video --size 1280x720
                   --pad "expect replays,right,right,a,wait 2,up,up,up,up,a,wait 1,up,right,right,a,wait 1,down,down,down,down,down,right,expect_focus rp_video_go,a,expect_action replay_export=258")
  add_test(NAME ui_host_pad_video_dialog_compact   # 960x540: the compact layout (labels left of the controls) keeps everything reachable
           COMMAND ui_host --headless --quiet --state replays_video --size 960x540
                   --pad "expect replays,right,right,a,wait 2,up,up,up,up,a,wait 1,up,right,right,a,wait 1,down,down,down,down,down,right,expect_focus rp_video_go,a,expect_action replay_export=258")
  add_test(NAME ui_host_pad_video_dialog_cancel
           COMMAND ui_host --headless --quiet --state replays_video --size 1280x720
                   --pad "expect replays,right,right,a,wait 2,b,wait 2,expect_no_action replay_export,expect_no_bahis_text Videoya çevir,expect replays,expect_no_action replay_back,expect_focus rp_video_0,a,wait 2,expect_bahis_text Videoya çevir,esc,wait 2,expect_no_bahis_text Videoya çevir,expect_no_action replay_export,expect_no_action replay_back")
  add_test(NAME ui_host_click_video_dialog
           COMMAND ui_host --headless --quiet --state replays_video --size 1920x1080
                   --pad "expect replays,wait 2,tap_item rp_video_0,wait 2,expect_bahis_text Videoya çevir,tap_item video_filter/seg3,wait 1,tap_item video_frame/seg0,wait 1,tap_item rp_video_go,expect_action replay_export=259,wait 2,tap_item rp_video_1,wait 2,tap_item rp_video_cancel,wait 2,expect_no_bahis_text Videoya çevir,expect_no_action replay_export")
  add_test(NAME ui_host_pad_video_dialog_remembered
           COMMAND ui_host --headless --quiet --state ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/states/replays_video_prefs.json --size 1280x720
                   --pad "expect replays,right,right,a,wait 2,a,expect_action replay_export=258")
  add_test(NAME ui_host_video_ses   # [3.5 VIDEO-SES] the dialog's own Müzik / Efektler sliders (also part of ui_host_states)
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_video_ses.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_video_ses PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_klip   # [3.7 P-KLIP] the replay player's «Paylaş» (every bar layout) and the clip card
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_klip.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_klip PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_anlar   # [3.7 P-ANLAR] «Paylaş»'s settings window, «Kaydet» on server replays, the kept ones in "Bu cihazda"
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_anlar.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_anlar PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_video1   # [3.7 P-VIDEO1] the marks of «Öne çıkan anlar», «Video oluştur», its settings window and card
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_video1.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_video1 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_video2   # [3.7 P-VIDEO2] «Kalite: Normal / Yüksek» and the file's size in the videos' settings window
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_video2.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_video2 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_cila2   # [3.7 P-CILA2] the Sunucu tab's cards by pad (H-429), other versions' matches (H-428), "CPU" in the moments
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_cila2.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_cila2 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_telefon   # [3.7 P-TELEFON] «Videoya çevir» on phones and tablets: rows, window, cards
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_telefon.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_telefon PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_cila4   # [3.7 P-CILA4] small things of replays and videos
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_cila4.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_cila4 PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_z_film   # [3.7 Z-FILM] «Spiker» in the video window
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_z_film.sh $<TARGET_FILE:ui_host>)
  add_test(NAME ui_host_z_anahtar   # [3.7 Z-ANAHTAR] "Spiker": the player's own Claude key
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_z_anahtar.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_z_film PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_p_galeri   # [3.7 P-GALERI] where a phone's finished video is
           COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host/check_p_galeri.sh $<TARGET_FILE:ui_host>)
  set_tests_properties(ui_host_p_galeri PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_video_dialog_phone_android
           COMMAND ui_host --headless --quiet --platform android --state replays_video --size 412x915
                   --pad "expect replays,tap_item rp_video_0,wait 2,expect_bahis_text Videoya çevir,expect_no_action replay_export,tap_item rp_video_go,expect_action replay_export")   # [3.7 P-TELEFON] ruling 419
  add_test(NAME ui_host_video_dialog_phone_ios
           COMMAND ui_host --headless --quiet --platform ios --state replays_video --size 393x852
                   --pad "expect replays,tap_item rp_video_0,wait 2,expect_bahis_text Videoya çevir,expect_no_action replay_export,tap_item rp_video_go,expect_action replay_export")   # [3.7 P-TELEFON] ruling 419
  add_test(NAME ui_host_video_dialog_absent_switch
           COMMAND ui_host --headless --quiet --platform switch --state replays --size 1280x720
                   --pad "expect replays,right,right,right,a,wait 2,expect_no_bahis_text Videoya çevir,expect_no_action replay_export")
  set_tests_properties(ui_host_pad_replays_video ui_host_pad_replays_no_video ui_host_pad_video_running_cancel ui_host_pad_video_done_close
                       ui_host_pad_video_failed_close ui_host_pad_video_dialog_choice ui_host_pad_video_dialog_compact ui_host_pad_video_dialog_cancel ui_host_click_video_dialog
                       ui_host_pad_video_dialog_remembered ui_host_video_dialog_phone_android ui_host_video_dialog_phone_ios
                       ui_host_video_dialog_absent_switch PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [REPLAY-IDX] a damaged replay: its Oynat (left of the first focus, Kaydet) opens the card "Bu tekrar bozuk, oynatılamıyor."
  # / "Silinsin mi?" with the focus on Kalsın; A (Kalsın) and B keep the file, left + A (Sil) deletes it; the phone layout too
  add_test(NAME ui_host_pad_replays_broken_keep
           COMMAND ui_host --headless --quiet --state replays_damaged --size 1280x720
                   --pad "expect replays,left,a,wait 2,expect_bahis_text oynatılamıyor.,a,wait 2,expect_no_action replay_delete,expect_no_bahis_text oynatılamıyor.,a,wait 2,b,wait 2,expect_no_action replay_delete,expect replays,expect_no_action replay_back")
  add_test(NAME ui_host_pad_replays_broken_delete
           COMMAND ui_host --headless --quiet --state replays_damaged --size 1280x720
                   --pad "expect replays,left,a,wait 2,left,a,expect_action replay_delete")
  add_test(NAME ui_host_pad_replays_broken_phone
           COMMAND ui_host --headless --quiet --state replays_damaged --platform android --size 844x390
                   --pad "expect replays,left,a,wait 2,expect_bahis_text oynatılamıyor.,left,a,expect_action replay_delete")
  set_tests_properties(ui_host_pad_replays_broken_keep ui_host_pad_replays_broken_delete ui_host_pad_replays_broken_phone
                       PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  add_test(NAME ui_host_pad_replay_bar_exit
           COMMAND ui_host --headless --quiet --state match_replay --size 1280x720 --pad "wait 3,b,expect_action replay_exit")
  add_test(NAME ui_host_pad_menu_replay_keep
           COMMAND ui_host --headless --quiet --state match_menu_replay_keep --size 1280x720
                   --pad "wait 3,down x8,a,expect_action replay_keep_current")
  set_tests_properties(ui_host_pad_replays_home ui_host_pad_replays_play ui_host_pad_replay_bar_exit ui_host_pad_menu_replay_keep
                       PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
  # [v3-pub] Kurulum by pad: the first missing row's "Dosya seç" has the focus (A = pick row 0); B does nothing on the
  # first run; with the file right, Devam has the focus; the Switch's fixed paths: "Tekrar kontrol et" until ready, then
  # Devam; the reopened board's B goes back; a click on the row's "Dosya seç". [E-FREEBIOS] ruling 283: one row (the
  # game file), so "down" reaches no second pick
  add_test(NAME ui_host_pad_setup_pick
           COMMAND ui_host --headless --quiet --state setup_empty
                   --pad "expect setup,a,expect_action setup_pick=0,down,a,expect_no_action setup_pick=1,b,expect_no_action back,expect setup")
  add_test(NAME ui_host_pad_setup_continue
           COMMAND ui_host --headless --quiet --state setup_ready --pad "expect setup,a,expect_action setup_continue")
  add_test(NAME ui_host_pad_setup_switch_recheck
           COMMAND ui_host --headless --quiet --state setup_switch_missing
                   --pad "expect setup,a,expect_action setup_recheck,expect_no_action setup_continue,expect_no_action setup_pick")
  add_test(NAME ui_host_pad_setup_switch_continue
           COMMAND ui_host --headless --quiet --state setup_switch_ready --pad "expect setup,a,expect_action setup_continue")
  add_test(NAME ui_host_pad_setup_reopen_back
           COMMAND ui_host --headless --quiet --state setup_reopen --pad "expect setup,b,expect_action back")
  add_test(NAME ui_host_click_setup_pick COMMAND ui_host --headless --state setup_empty --size 1280x800 --click 686,260)
  set_tests_properties(ui_host_click_setup_pick PROPERTIES PASS_REGULAR_EXPRESSION "\\[action\\] setup_pick text='' text2='' index=-1 value=0")
  set_tests_properties(ui_host_pad_setup_pick ui_host_pad_setup_continue ui_host_pad_setup_switch_recheck ui_host_pad_setup_switch_continue
                       ui_host_pad_setup_reopen_back ui_host_click_setup_pick PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()

if(BLT2_BUILD_TESTS)
  # [B1] the menu sounds' mixer and bank (sfx/, std only), and the bank against its generator (tools/sfx/gen_menu_sfx.py)
  add_executable(sfx_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/sfx_tests/main.cpp)
  target_include_directories(sfx_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(sfx_tests PRIVATE blt2_warnings)
  add_test(NAME sfx_tests COMMAND sfx_tests)
  find_program(BLT2_PYTHON3 python3)
  if(BLT2_PYTHON3)
    add_test(NAME sfx_bank_generated
             COMMAND ${BLT2_PYTHON3} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/sfx/gen_menu_sfx.py --check ${CMAKE_CURRENT_SOURCE_DIR}/sfx/menu_sfx_bank.h)
  endif()
  file(GLOB BLT2_APP_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/app_tests/*.cpp)
  # [R3-CR-2] the game's save writer (std only) is tested here too, in every build (tests/app_tests/test_save_file.cpp)
  add_executable(app_tests ${BLT2_APP_TEST_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/session/save_file.cpp)
  # [SONAN2 R1] the Son An recorder (std only) is checked ROM-free in tests/app_tests/test_sonan_ring.cpp
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ui/sonan/ring.cpp)
  target_link_libraries(app_tests PRIVATE blt2_app blt2_warnings)
  # [3.7 M-PARTI2 MP-1] with ccache's CCACHE_BASEDIR __FILE__ is relative to the build folder: main.cpp then starts there, so the
  # tests that find the sources from __FILE__ (test_util.h repo_root and others) work from any folder
  target_compile_definitions(app_tests PRIVATE BLT2_TEST_BUILD_DIR="${CMAKE_BINARY_DIR}")
  add_test(NAME app_tests COMMAND app_tests)
  # [v3.1 KARNE] the Maç Karnesi tally on synthetic RAM (session/karne_ram.cpp is std only)
  add_executable(session_karne_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_karne/karne_test.cpp
                 ${CMAKE_CURRENT_SOURCE_DIR}/session/karne_ram.cpp)
  target_include_directories(session_karne_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME session_karne COMMAND session_karne_test)
  # [3.7 X-KONSOL H-128 / H-029] a session built beside the drawing loop (host/common/session_starter.h), 5 s long, under the address
  # and the thread sanitizer
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT WIN32)
    foreach(_san address thread)
      add_executable(session_starter_test_${_san} ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_starter/session_starter_test.cpp)
      target_include_directories(session_starter_test_${_san} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
      target_compile_options(session_starter_test_${_san} PRIVATE -O1 -g -fsanitize=${_san})
      target_link_options(session_starter_test_${_san} PRIVATE -fsanitize=${_san})
      add_test(NAME session_starter_${_san} COMMAND session_starter_test_${_san})
    endforeach()
  endif()

  find_program(BLT2_BASH_TEST bash)
  if(BLT2_BASH_TEST)
    add_test(NAME layers COMMAND ${BLT2_BASH_TEST} ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_layers.sh
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endif()
  if(BLT2_IDENTITY_UI)
    set(_ui_expected ON)
  else()
    set(_ui_expected OFF)
  endif()
  add_test(NAME identity_scope
           COMMAND ${CMAKE_COMMAND} -DMANIFEST=${CMAKE_BINARY_DIR}/identity_manifest.txt -DUI_EXPECTED=${_ui_expected}
                   -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_identity_manifest.cmake)
  # [REPLAY-SIMID] the simulation identity's file list: every file of the watched directories classified, the OUT
  # directories pinned (cmake/check_sim_scope.cmake; docs/v35/REPLAY-SIMID.md)
  add_test(NAME sim_identity_scope
           COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/.. -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_sim_scope.cmake)
endif()

# ---------------------------------------------------------------------------------------------------------
# track A2 (additive): the desktop host (host/desktop) and the stub session (session/session_stub.cpp).
#   blt2_host_desktop   host/desktop/* except main: window, router, platform services, automation port, loop.
#                       The real app links the same library with the real session (cmake/blt2_app.cmake).
#   blt2_session_stub   a fake EngineSession + ram_view (test patterns, fake RAM, a real wmnet relay link in rooms)
#   blt2 (stub build)   main_desktop.cpp + both; host_tests: the input-routing table and a headless host run.
# Swap: -DBLT2_SESSION_STUB=OFF -DBLT2_BUILD_APP=ON builds `blt2` with the real session (owner's Mac).
option(BLT2_SESSION_STUB "Link the stub session (session/session_stub.cpp) instead of the real one" ON)
option(BLT2_BUILD_HOST "Build the desktop host (needs SDL2)" ON)
if(WIN32)
  target_link_libraries(blt2_app PUBLIC ws2_32)   # app/net_sock (Winsock); the mingw link of app_tests needed it too
endif()
if(BLT2_BUILD_HOST AND BLT2_HAVE_SDL2)
  file(GLOB BLT2_HOST_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/*.cpp)
  list(REMOVE_ITEM BLT2_HOST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/main_desktop.cpp)
  if(APPLE AND NOT IOS)   # [h265] macOS has its own video writer (host/macos/video_writer_macos.mm); the others use the "none" one
    list(REMOVE_ITEM BLT2_HOST_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/video_writer_none.cpp)
  endif()
  # gl_present.cpp is in every build: [v3-upscale] the soft build's GL present mode draws with it too
  add_library(blt2_host_desktop STATIC ${BLT2_HOST_SOURCES})
  target_link_libraries(blt2_host_desktop PUBLIC blt2_ui blt2_app blt2_imgui_sdl blt2_present PRIVATE blt2_warnings)
  # [3.7 Z-ANAHTAR] the player's own Claude key (host/desktop/own_key_host.h): the prompt file, the system's safe store and its HTTPS
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_istem.cmake)
  blt2_embed_istem(blt2_host_desktop)
  if(APPLE)
    enable_language(OBJCXX)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/own_key_apple.mm)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/own_key_apple.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(blt2_host_desktop PUBLIC "-framework Foundation" "-framework Security")
  elseif(WIN32)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/windows/own_key_win.cpp)
    target_link_libraries(blt2_host_desktop PUBLIC winhttp advapi32)
  endif()
  # [v3-pub] the Kurulum's "Dosya seç": NSOpenPanel on macOS, GetOpenFileNameW (comdlg32) on Windows (host/desktop/file_dialog.h)
  if(APPLE AND NOT IOS)   # [IOS-OS] the AppKit files are the macOS ones (iOS: the host's own picker, IOS-1)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    enable_language(OBJCXX)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/file_dialog_macos.mm)
    # [v3-voice2] review V5R-P1: NSWindow occlusionState and the Quartz session (lock screen) for host/desktop/window_presence.h
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/window_presence_macos.mm)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/display_clock_macos.mm)   # [3.7 X-60HZ]
    target_link_libraries(blt2_host_desktop PUBLIC "-framework AppKit" "-framework CoreGraphics" "-framework IOKit" "-framework Metal" "-framework QuartzCore")
    # [h265] "Videoya çevir": HEVC through VideoToolbox/AVFoundation (system frameworks), ARC; the x86_64 slice compiles to "unsupported"
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/host/macos/video_writer_macos.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/macos/video_writer_macos.mm)
    target_link_libraries(blt2_host_desktop PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
                          "-framework VideoToolbox" "-framework Foundation")
  elseif(APPLE)
    set(CMAKE_OBJCXX_STANDARD 17)
    enable_language(OBJCXX)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/display_clock_ios.mm)   # [3.7 X-60HZ2]
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/display_clock_ios.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(blt2_host_desktop PUBLIC "-framework QuartzCore" "-framework UIKit")
  elseif(WIN32)
    target_link_libraries(blt2_host_desktop PUBLIC comdlg32)
    # [3.7 P-KLIP] the replay clip: Media Foundation's sink writer, H.264 + AAC (system DLLs: mfplat, mfreadwrite; mfuuid is static)
    target_sources(blt2_host_desktop PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/host/windows/clip_writer_mf.cpp)
    target_link_libraries(blt2_host_desktop PUBLIC mfplat mfreadwrite mfuuid ole32)
  endif()
  target_compile_definitions(blt2_host_desktop PUBLIC BLT2_SESSION_STUB=$<BOOL:${BLT2_SESSION_STUB}>)
endif()
if(BLT2_BUILD_HOST AND BLT2_HAVE_SDL2 AND BLT2_SESSION_STUB)
  # the wmnet client of wp2/net_src, referenced in place and unchanged (wp2/NET_SRC_SHA256.txt), C++20 as in wp2
  set(BLT2_WP2_NET ${CMAKE_CURRENT_SOURCE_DIR}/../wp2/net_src)
  set(BLT2_STUB_WMNET OFF)
  if(EXISTS ${BLT2_WP2_NET}/wm_net.cpp)
    add_library(blt2_wmnet STATIC ${BLT2_WP2_NET}/wm_net.cpp ${BLT2_WP2_NET}/wm_net_codec.cpp ${BLT2_WP2_NET}/wm_net_crypto.cpp
                ${BLT2_WP2_NET}/wm_net_impair.cpp ${BLT2_WP2_NET}/wm_net_link.cpp)
    target_include_directories(blt2_wmnet PUBLIC ${BLT2_WP2_NET})
    set_target_properties(blt2_wmnet PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    if(TARGET Threads::Threads)
      target_link_libraries(blt2_wmnet PUBLIC Threads::Threads)
    endif()
    if(WIN32)
      target_link_libraries(blt2_wmnet PUBLIC ws2_32 bcrypt winmm)
    endif()
    set(BLT2_STUB_WMNET ON)
  endif()
  # [v22-s1] session/v22_ram.cpp (std only): the stub's ram_view reads the team bytes with it, as the real one does
  add_library(blt2_session_stub STATIC ${CMAKE_CURRENT_SOURCE_DIR}/session/session_stub.cpp
              ${CMAKE_CURRENT_SOURCE_DIR}/session/v22_ram.cpp)
  target_include_directories(blt2_session_stub PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(blt2_session_stub PUBLIC blt2_sdl2 PRIVATE blt2_warnings)
  target_compile_definitions(blt2_session_stub PRIVATE BLT2_STUB_WMNET=$<BOOL:${BLT2_STUB_WMNET}>)
  if(BLT2_STUB_WMNET)
    target_link_libraries(blt2_session_stub PRIVATE blt2_wmnet)
  endif()

  add_executable(blt2 ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/main_desktop.cpp)
  target_link_libraries(blt2 PRIVATE blt2_host_desktop blt2_session_stub blt2_warnings)
  target_compile_definitions(blt2 PRIVATE BLT2_DEFAULT_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")

  if(APPLE AND NOT IOS)   # [h265] the replay -> HEVC export against the real VideoToolbox writer, checked with AVFoundation
    add_executable(video_export_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/video_export/video_export_tests.mm)
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/tests/video_export/video_export_tests.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(video_export_tests PRIVATE blt2_host_desktop blt2_session_stub blt2_warnings "-framework ImageIO"
                          "-framework UniformTypeIdentifiers" "-framework CoreGraphics")
    target_compile_definitions(video_export_tests PRIVATE BLT2_TEST_FONTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts")   # [3.5 VIDEO-CERCEVE]
    add_test(NAME video_export_tests COMMAND video_export_tests)
    # BLT2_VIDEO_EXPORT=off (and so Intel Macs) must report "not supported": the button is hidden
    add_test(NAME video_export_off COMMAND video_export_tests --supported)
    set_tests_properties(video_export_off PROPERTIES ENVIRONMENT "BLT2_VIDEO_EXPORT=off" PASS_REGULAR_EXPRESSION "supported=0")
    # [3.7 P-KLIP] BLT2_CLIP_EXPORT=off: the replay player's «Paylaş» is not drawn
    add_test(NAME clip_export_off COMMAND video_export_tests --supported)
    set_tests_properties(clip_export_off PROPERTIES ENVIRONMENT "BLT2_CLIP_EXPORT=off" PASS_REGULAR_EXPRESSION "clip_supported=0")
  endif()
  if(WIN32)   # [3.7 P-CILA] the clip on Windows: host/windows/clip_writer_mf.cpp, checked with Media Foundation's source reader
    add_executable(clip_win_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/video_export/clip_win_tests.cpp)
    target_link_libraries(clip_win_tests PRIVATE blt2_host_desktop blt2_session_stub blt2_warnings)
    add_test(NAME clip_win_tests COMMAND clip_win_tests)
    add_test(NAME clip_win_off COMMAND clip_win_tests --supported)
    set_tests_properties(clip_win_off PROPERTIES ENVIRONMENT "BLT2_CLIP_EXPORT=off" PASS_REGULAR_EXPRESSION "clip_supported=0")
  endif()
  if(APPLE OR WIN32)   # [3.7 Z-ANAHTAR] the own Claude key with the real store and HTTPS: tools/own_key_gate.py runs it (not in ctest: it needs the keychain)
    add_executable(own_key_tool ${CMAKE_CURRENT_SOURCE_DIR}/tests/own_key/own_key_tool.cpp)
    target_link_libraries(own_key_tool PRIVATE blt2_host_desktop blt2_session_stub blt2_warnings)
  endif()
  add_executable(host_tests ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/tests/host_tests.cpp)
  target_link_libraries(host_tests PRIVATE blt2_host_desktop blt2_session_stub blt2_warnings)
  target_compile_definitions(host_tests PRIVATE BLT2_DEFAULT_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
  add_test(NAME host_tests COMMAND host_tests)
  # [v3 polish 1, V2-3] the v3 first run (Kurulum first) in its own process, in every build (AppConfig::v3_setup is set by
  # the test itself)
  add_test(NAME host_tests_v3_first_run COMMAND host_tests v3_first_run)
  # [v3-voice2] review V3R-1: "Hep açık" pauses while Kurulum's file dialog blocks the loop (own process: voice variables)
  add_test(NAME host_tests_voice_dialog COMMAND host_tests voice_dialog_pause)
  # [v3-voice2] review V5R-P1: "Hep açık" waits while the window cannot be seen (focused and drawing); the platform probe
  # on a real hidden window (own processes: voice variables; the probe needs the platform's video driver, not dummy)
  add_test(NAME host_tests_voice_unseen COMMAND host_tests voice_unseen_window)
  add_test(NAME host_tests_window_presence COMMAND host_tests window_presence_probe)
  add_test(NAME host_tests_present_bound COMMAND host_tests present_bound)   # [mac-ses] AIR1-1
  add_test(NAME host_smoke_shot
           COMMAND blt2 --headless --size 1280x720 --frames 20 --no-prewarm --quiet --shot ${CMAKE_BINARY_DIR}/host_smoke.png)
  add_test(NAME host_cli_placeholder COMMAND blt2 --cli --rom x.nds)
  set_tests_properties(host_cli_placeholder PROPERTIES PASS_REGULAR_EXPRESSION "CLI mode lives in the real session build")
  set_tests_properties(host_tests_v3_first_run host_tests_voice_dialog host_tests_voice_unseen host_tests_window_presence host_tests_present_bound
                       host_smoke_shot PROPERTIES
                       ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;BLT2_NO_EXTERNAL_OPEN=1;BLT2_CONFIG_DIR=${CMAKE_BINARY_DIR}/host_test_cfg")
  # [CILA2-UI] REV-OWNER0911-2: host_tests pins the main-thread loop (BLT2_EMU_THREAD=0: the Windows and GL builds' path; the macOS
  # default is the emulation thread since ruling 120), host_tests_emu_thread below the emulation thread
  set_tests_properties(host_tests PROPERTIES
                       ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;BLT2_NO_EXTERNAL_OPEN=1;BLT2_CONFIG_DIR=${CMAKE_BINARY_DIR}/host_test_cfg;BLT2_EMU_THREAD=0")
  # [T2-17] the same end-to-end host tests with every session on the emulation thread (BLT2_EMU_THREAD=1, emu_thread.h;
  # docs/v31/w1_T217.md); their own data folder, so both runs can share a ctest -j
  add_test(NAME host_tests_emu_thread COMMAND host_tests)
  set_tests_properties(host_tests_emu_thread PROPERTIES
                       ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;BLT2_NO_EXTERNAL_OPEN=1;BLT2_CONFIG_DIR=${CMAKE_BINARY_DIR}/host_test_cfg_emu;BLT2_EMU_THREAD=1")
  # task E: `action quit` in a match -> exit 0 within 2 s, settings written, session_destroyed why=quit (blt2 on 127.0.0.1)
  # [v3 polish 1, V2-3] a v3 build passes --v3: the first start must be Kurulum, then the 2.x flow of the same stub binary
  add_test(NAME host_v21_quit COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/tests/v21_quit.py $<TARGET_FILE:blt2> ${CMAKE_BINARY_DIR}/host_v21_quit
           $<$<BOOL:${BLT2_V3_SETUP}>:--v3>)
  # [T2-17] quit from a match within 2 s with the session on the emulation thread (its destroy joins that thread)
  add_test(NAME host_v21_quit_emu_thread COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/tests/v21_quit.py $<TARGET_FILE:blt2>
           ${CMAKE_BINARY_DIR}/host_v21_quit_emu $<$<BOOL:${BLT2_V3_SETUP}>:--v3>)
  set_tests_properties(host_v21_quit_emu_thread PROPERTIES ENVIRONMENT "BLT2_EMU_THREAD=1")
  # [v22-polish-2] F-1: BLT2_KEY_SCRIPT set -> the owner's keyboard / pads never reach the UI (stand-ins: `vpad attach X
  # physical`, `input key K tap physical`); the tagged `input` events and plain vpads still drive it
  add_test(NAME host_key_script_input COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/host/desktop/tests/key_script_input.py
           $<TARGET_FILE:blt2> ${CMAKE_BINARY_DIR}/host_key_script_input $<$<BOOL:${BLT2_V3_SETUP}>:--v3>)
  # [SONAN2 R3] the Son An prototype on the stub session, ROM-free: battle, round decided (survivors cut), board, rings freed
  # (BLT2_SONAN=1 is set by the script itself; the script imports the ROM-based gate helpers but never reads the ROM here)
  add_test(NAME host_sonan_stub COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/tools/sonan_demo.py --stub
           --bin $<TARGET_FILE:blt2> --out ${CMAKE_BINARY_DIR}/host_sonan_stub)
  # [CILA host_sonan_stub] ports of its own (u3_gates.py shifts 27801../19970.. by this): a parallel gate job on this Mac holding
  # 27801 made the test fail once (3 Nov). 28301.. / 20470.. are used by no other gate.
  set_tests_properties(host_sonan_stub PROPERTIES ENVIRONMENT "BLT2_GATE_PORT_OFFSET=500")
endif()

# ---------------------------------------------------------------------------------------------------------
# the real app: track A, owner's Mac only
if(BLT2_BUILD_APP)
  if(BLT2_SESSION_STUB)
    message(FATAL_ERROR "BLT2_BUILD_APP=ON needs -DBLT2_SESSION_STUB=OFF (the stub build already defines `blt2`)")
  endif()
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_app.cmake)
endif()

# ---------------------------------------------------------------------------------------------------------
# task H (v2.2 V22-REPLAY, docs/V22_REPLAY.md): match replays. Additive block.
#   blt2_zstd   the vendored zstd v1.5.7 single-file amalgamation (third_party/zstd/PIN.txt), C, linked PRIVATE into
#               blt2_app (app/replay/*: the .blt2rep format, Recorder/Reader, the store). Its own warnings are not ours.
#   replay_ui   tests/replay_ui: the "Tekrarlar" board and the playback bar on ui_host's SDL dummy + software renderer.
#   The Switch probe (host/switch/CMakeLists.txt globs app/*.cpp) needs the same blt2_zstd: see docs/V22_REPLAY.md 6.
enable_language(C)
add_library(blt2_zstd STATIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd/zstd.c)
target_include_directories(blt2_zstd PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zstd)
set_target_properties(blt2_zstd PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(TARGET Threads::Threads)
  target_link_libraries(blt2_zstd PRIVATE Threads::Threads)   # ZSTD_MULTITHREAD is baked into the amalgamation
endif()
target_link_libraries(blt2_app PRIVATE blt2_zstd)

if(BLT2_BUILD_TESTS)
  # REL-1 (docs/RELEASE_2_0.md): the inline virtual EngineSession::read_ram (session/session_api.h) pulls in
  # ram_view::read, so app_tests does not link with GCC; ram_view.cpp is std only (it includes session_api.h alone).
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/session/ram_view.cpp)
  # [v22-s1] the v2.2 RAM reads and the profile-name rule (std only; ram_view.cpp calls read_teams)
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/session/v22_ram.cpp)
  # [v3.1 REC-AUTO] the auto walk (std only; tests/app_tests/test_auto_walk.cpp)
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/session/auto_walk.cpp)
  # [DURUM-CEKIRDEK] the round-start state container (std + zstd; tests/app_tests/test_durum_box.cpp, golden vectors)
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/session/durum_box.cpp)
  # [3.6 DURUM-UYGULAMA] the app blob and the scorecard's save / restore (std only; tests/app_tests/test_durum_app.cpp)
  target_sources(app_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/session/durum_app.cpp ${CMAKE_CURRENT_SOURCE_DIR}/session/karne_ram.cpp)
  target_link_libraries(app_tests PRIVATE blt2_zstd)
  target_compile_definitions(app_tests PRIVATE BLT2_DURUM_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/durum")
endif()

if(BLT2_BUILD_UI_HOST AND BLT2_HAVE_SDL2)
  file(GLOB BLT2_REPLAY_UI_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_ui/*.cpp)
  add_executable(replay_ui ${BLT2_REPLAY_UI_SOURCES})
  target_include_directories(replay_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_host)   # png_writer.h, read-only
  target_link_libraries(replay_ui PRIVATE blt2_ui blt2_imgui_sdl blt2_warnings)
  target_compile_definitions(replay_ui PRIVATE BLT2_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
  add_test(NAME replay_ui_shots COMMAND replay_ui --headless --all-shots ${CMAKE_BINARY_DIR}/replay_shots)
  add_test(NAME replay_ui_pad COMMAND replay_ui --headless --pad-tests)
  set_tests_properties(replay_ui_shots replay_ui_pad PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
endif()
# [v22-replay wire] blt2_replay_tool: a .blt2rep as text, for the replay gates (tools/v22_replay_gate.py,
# docs/V22_REPLAY_WIRE.md); the app's own Reader, nothing else
if(BLT2_BUILD_TESTS)
  add_executable(blt2_replay_tool ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_tool/main.cpp)
  target_link_libraries(blt2_replay_tool PRIVATE blt2_app blt2_warnings)
endif()

# ---------------------------------------------------------------------------------------------------------
# [v3-upscale] the display filters (docs/V3_UPSCALE.md): present_tests = the 59.5 FPS check / watchdog and the xBRZ port
# on the CPU; present_gl = the GLSL xBRZ against that CPU port byte for byte and the CRT program, in one hidden GL window
# (a real video driver; it skips itself under SDL_VIDEODRIVER=dummy)
if(BLT2_BUILD_TESTS AND TARGET blt2_present)
  add_executable(present_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/present_tests/main.cpp)
  target_link_libraries(present_tests PRIVATE blt2_present blt2_warnings)
  add_test(NAME present_tests COMMAND present_tests)
  add_test(NAME present_gl COMMAND present_tests --gl)
  # [3.5 VIDEO-CERCEVE] the exported video's filter and A1 frame on the CPU (present/video_frame.*), ROM-free; ui/theme.h is read
  # for the colour checks only (imgui.h for ImU32)
  add_executable(video_frame_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/video_frame/video_frame_tests.cpp)
  target_link_libraries(video_frame_tests PRIVATE blt2_present blt2_imgui blt2_warnings)
  add_test(NAME video_frame_tests COMMAND video_frame_tests ${CMAKE_CURRENT_SOURCE_DIR}/assets/fonts)
endif()

# ---------------------------------------------------------------------------------------------------------
# [v22-party] V22 online party (docs/V22_PARTY_NET.md 8a): the wmnet codec against THIS tree's crate golden vectors (G-6;
# the 1.0 test pointed at the 1.0 crate) and the client's PARTY_INPUT datagrams against a scripted relay on 127.0.0.1
# (UDP 27890-27899). Both link blt2_wmnet (the stub build's or the real app's), so they exist wherever wp2/net_src does.
if(BLT2_BUILD_TESTS AND TARGET blt2_wmnet)
  set(NDS_BLT2_NET_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../net/blt2-net" CACHE PATH "blt2-net crate of this tree (B2W/2 golden vectors)")
  add_executable(wm_net_golden_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/wm_net/wm_net_golden_test.cpp)
  add_executable(wm_net_party_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/wm_net/wm_net_party_test.cpp)
  foreach(t wm_net_golden_test wm_net_party_test)
    target_link_libraries(${t} PRIVATE blt2_wmnet)
    set_target_properties(${t} PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  endforeach()
  if(EXISTS "${NDS_BLT2_NET_DIR}/tests/golden/b2w2_vectors.txt")
    add_test(NAME wm_net_golden COMMAND wm_net_golden_test "${NDS_BLT2_NET_DIR}/tests/golden/b2w2_vectors.txt")
  else()
    message(STATUS "app20: ${NDS_BLT2_NET_DIR}/tests/golden/b2w2_vectors.txt not found; wm_net_golden_test is built but not registered")
  endif()
  add_test(NAME wm_net_party COMMAND wm_net_party_test)
endif()

# [3.6 H-IZ-GUNLUK] the clean layer's NDS_WMNET_DS_TRACE (session/ds_trace.cpp): synthetic sets, no ROM, no network; the python
# check runs the file through the gates' own readers (tools/ds_trace_check.py). The unit is the clean-layer body in every build.
if(BLT2_BUILD_TESTS AND TARGET blt2_wmnet AND NOT WIN32)   # POSIX setenv/unistd in the test
  add_executable(ds_trace_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/ds_trace/ds_trace_test.cpp
                 ${CMAKE_CURRENT_SOURCE_DIR}/session/ds_trace.cpp)
  target_include_directories(ds_trace_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_definitions(ds_trace_test PRIVATE BLT2_WM_LAYER_CLEAN=1)
  target_link_libraries(ds_trace_test PRIVATE blt2_wmnet)
  set_target_properties(ds_trace_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  add_test(NAME ds_trace COMMAND ds_trace_test)
  # [3.6 H-IZ-GUNLUK, W2-6] the hitch log's logs= field (session/frame_logs.cpp on synthetic frames; the guest-RAM probe reader is stubbed)
  add_executable(hitch_logs_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/ds_trace/hitch_logs_test.cpp
                 ${CMAKE_CURRENT_SOURCE_DIR}/session/frame_logs.cpp)
  target_include_directories(hitch_logs_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/session ${CMAKE_CURRENT_SOURCE_DIR}/../wp2/shim)
  set_target_properties(hitch_logs_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  add_test(NAME hitch_logs COMMAND hitch_logs_test)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME ds_trace_readers COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/ds_trace_check.py
             --test-binary $<TARGET_FILE:ds_trace_test>)
  endif()
endif()

# [3.7 U-SURUM, VERS-37] the release's version is the same in every place that carries it (packages, notes, crate), and the check sees each of them
if(BLT2_BUILD_TESTS AND NOT WIN32)   # the Windows stage holds only part of the tree
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME version_places COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/../tools/pkg/version_check.py)
    add_test(NAME version_places_selftest COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/../tools/pkg/version_check.py --selftest)
  endif()
endif()

# ---------------------------------------------------------------------------------------------------------
# [v3-r-app] V3-SWPARTY C1 (bomberman-lt2 docs/release/V3_SWPARTY_PLAN.md 5.1; docs/V3_R_APP.md): the real session's
# assign_pads against eight identical SDL virtual pads (the Switch's slots) and the app's Switch input document. Needs the
# real session (blt2_session: the owner's Mac build); no ROM, no BIOS, no network.
if(BLT2_BUILD_TESTS AND TARGET blt2_session)
  add_executable(session_party_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/session_party/main.cpp)
  target_link_libraries(session_party_test PRIVATE blt2_session blt2_app)
  set_target_properties(session_party_test PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  add_test(NAME session_party COMMAND session_party_test)
  set_tests_properties(session_party PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ---------------------------------------------------------------------------------------------------------
# [v3-voice] voice chat (docs/V3_VOICE.md; PLAN 8.1 rulings 54 and 60). Additive block, desktop only (the Switch build in
# host/switch has no voice: AppConfig::voice_available stays false there and the UI shows nothing).
#   blt2_opus     libopus 1.6.1, vendored (third_party/opus/PIN.txt), float, no intrinsics, no DNN
#   blt2_speexdsp [v3-voice2] SpeexDSP 1.2.1, vendored (third_party/speexdsp/PIN.txt): echo canceller + preprocessor
#   blt2_voice    voice/: the B2V/1 wire, Opus, jitter buffers, the engine (UDP + playout ring), the capture DSP (echo
#                 cancellation, noise suppression, automatic gain, gains, limiter); std + opus + speexdsp + app/net_sock
#   voice_tests   unit (crypto / golden vectors / jitter / Opus) and, with BLT2_SERVER_BIN, e2e against blt2-server
# The host (host/desktop/voice_host.cpp) owns the microphone, the voice output and push-to-talk and registers the engine
# with the game's audio callback (session/voice_mix_hook.h). voice/, third_party/opus and third_party/speexdsp are not
# identity inputs (they cannot reach the game); the wiring in host/, app/, session/ and this file is.
enable_language(C)
include(${CMAKE_CURRENT_SOURCE_DIR}/third_party/opus/opus_sources.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/third_party/speexdsp/speexdsp_sources.cmake)   # [v3-voice2]
file(GLOB BLT2_VOICE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/voice/*.cpp)
add_library(blt2_voice STATIC ${BLT2_VOICE_SOURCES})
target_include_directories(blt2_voice PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(blt2_voice PUBLIC blt2_app PRIVATE blt2_opus blt2_speexdsp blt2_warnings)
if(TARGET Threads::Threads)
  target_link_libraries(blt2_voice PUBLIC Threads::Threads)
endif()
if(BLT2_CHECK_LAYERS AND TARGET blt2_check_layers)
  add_dependencies(blt2_voice blt2_check_layers)
endif()
# [v3 app polish, VI-6] voice chat is a v3 feature: the app links the engine (and Opus) only where it has voice chat.
# BLT2_VOICE: auto (the default) = BLT2_V3_SETUP, so the v3 OFF (2.x) builds of this line carry no voice code; ON / OFF
# force it (a gate that wants a 2.x build with voice). blt2_voice and voice_tests build in every configuration (the
# engine's own unit and e2e tests); host/desktop/voice_host.h has a stand-in without it (BLT2_VOICE_IN_APP=0).
set(BLT2_VOICE "auto" CACHE STRING "voice chat in the app: auto (= BLT2_V3_SETUP) | ON | OFF")
set_property(CACHE BLT2_VOICE PROPERTY STRINGS auto ON OFF)
if(BLT2_VOICE STREQUAL "auto")
  set(BLT2_VOICE_IN_APP ${BLT2_V3_SETUP})
elseif(BLT2_VOICE)
  set(BLT2_VOICE_IN_APP ON)
else()
  set(BLT2_VOICE_IN_APP OFF)
endif()
message(STATUS "app20: voice chat in the app ${BLT2_VOICE_IN_APP} (BLT2_VOICE=${BLT2_VOICE})")
if(TARGET blt2_host_desktop)
  if(BLT2_VOICE_IN_APP)
    target_link_libraries(blt2_host_desktop PUBLIC blt2_voice)
    target_compile_definitions(blt2_host_desktop PUBLIC BLT2_VOICE_IN_APP=1)
  else()
    target_compile_definitions(blt2_host_desktop PUBLIC BLT2_VOICE_IN_APP=0)
  endif()
endif()
# [3.7 P-YEREL-PARTI] (docs/v37/P-YEREL-PARTI.md) the desktop app (Mac, Windows) records a Party match's server replay with app20/lansrv's
# recorder (lansrv/src/party_rec.h; its store, batching and writer are the LAN server's own): lansrv's sources but the program's main,
# compiled into the app as the Switch, Android and PS4 builds already do (they host LAN rooms in-process). BLT2_PARTY_REC=1 turns the
# glue on in host/common/app_config_fill.h. Android (android/CMakeLists.txt, octo_lansrv) and iOS (ios/app/CMakeLists.txt) set their own.
if(BLT2_BUILD_APP AND TARGET blt2 AND NOT ANDROID AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  file(GLOB BLT2_DESK_LANSRV_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/lansrv/src/*.cpp)
  list(FILTER BLT2_DESK_LANSRV_SOURCES EXCLUDE REGEX "/main_lansrv\\.cpp$")
  list(SORT BLT2_DESK_LANSRV_SOURCES)
  add_library(blt2_lansrv_desk STATIC ${BLT2_DESK_LANSRV_SOURCES})
  target_include_directories(blt2_lansrv_desk PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/lansrv/src ${CMAKE_CURRENT_SOURCE_DIR})
  target_compile_options(blt2_lansrv_desk PRIVATE -ffp-contract=off -fno-fast-math -Wno-unused-parameter)
  set_target_properties(blt2_lansrv_desk PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  target_link_libraries(blt2_lansrv_desk PUBLIC blt2_wmnet blt2_app blt2_voice PRIVATE blt2_warnings)
  target_link_libraries(blt2 PRIVATE blt2_lansrv_desk)
  target_compile_definitions(blt2 PRIVATE BLT2_PARTY_REC=1)
endif()
if(BLT2_BUILD_TESTS)
  add_executable(voice_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/voice_tests/main.cpp
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/voice_tests/dsp_tests.cpp
                             ${CMAKE_CURRENT_SOURCE_DIR}/tests/voice_tests/mic_test_tests.cpp)   # [3.6 MIK-TEST]
  target_link_libraries(voice_tests PRIVATE blt2_voice blt2_app blt2_warnings)
  set(BLT2_VOICE_GOLDEN "${CMAKE_CURRENT_SOURCE_DIR}/../net/blt2-net/tests/golden/b2v1_vectors.txt")
  add_test(NAME voice_unit COMMAND voice_tests unit ${BLT2_VOICE_GOLDEN})
  add_test(NAME voice_dsp COMMAND voice_tests dsp)   # [v3-voice2] echo cancellation, AGC, gains, alignment (synthetic)
  add_test(NAME voice_mictest COMMAND voice_tests mictest)   # [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test (synthetic)
  # two and four engines with injected audio in a 127.0.0.1 room (UDP 26797); skipped (77) without a blt2-server
  set(BLT2_VOICE_SERVER_BIN "${CMAKE_CURRENT_SOURCE_DIR}/../net/blt2-net/target/release/blt2-server" CACHE FILEPATH
      "blt2-server for the voice e2e test")
  add_test(NAME voice_e2e COMMAND voice_tests e2e ${CMAKE_BINARY_DIR})
  set_tests_properties(voice_e2e PROPERTIES ENVIRONMENT "BLT2_SERVER_BIN=${BLT2_VOICE_SERVER_BIN}" SKIP_RETURN_CODE 77
                       TIMEOUT 120 RUN_SERIAL TRUE)
endif()

# [SEC-4 r3] the seeded fuzz targets (tests/fuzz/sec4_seeded.cmake; docs/v35/SEC-4.md): ctests sec4_fuzz_<target>
if(BLT2_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING)
  include(${CMAKE_CURRENT_SOURCE_DIR}/tests/fuzz/sec4_seeded.cmake)
endif()
