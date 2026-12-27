# android/CMakeLists.txt -- AND-2 skeleton, AND-3 real app (docs/v35/AND-2.md, AND-3.md): the Octoblast Android app, native
# part (arm64-v8a, API 26+).
#
#   libSDL2.so   SDL2 2.32.10 from the approved source archive (-DSDL2_SOURCE_DIR, made by tools/prepare_sdl.sh or the
#                Gradle task prepareSdl; nothing of SDL is committed)
#   libmain.so   SDL's app library (SDLActivity loads "SDL2" then "main"): app20's REAL app (AND-3), i.e. app20/CMakeLists.txt
#                added as a subdirectory with the real session (BLT2_BUILD_APP=ON, BLT2_SESSION_STUB=OFF: the melonDS core
#                906e9eb + wp2/patches, the A64 JIT with fastmem forced off by AND-OS, the frozen wp2/net_src layer), the
#                desktop host (host/desktop with its small __ANDROID__ branches) and its main (host/desktop/main_desktop.cpp,
#                renamed blt2_desktop_main), behind src/android_main.cpp (SDL_main: logs to logcat, assets from the APK,
#                the TEST channel's test environment file, the SDL hints of the phone).
#
# Built by Gradle (android/app, externalNativeBuild) or by hand with tools/build_nogradle.sh. android/ is outside every room
# identity file list; the room identity of this app is app20's own static identity (the same files as the desktop's), built
# here by app20/cmake/blt2_app.cmake exactly as on the desktop, with the policy android_room_class.cmake decides (AND-ID).
cmake_minimum_required(VERSION 3.16)
project(octoblast_android C CXX)

get_filename_component(OCTO_REPO "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(OCTO_APP20 ${OCTO_REPO}/app20)

set(SDL2_SOURCE_DIR "" CACHE PATH "SDL2 2.32.10 source tree (android/tools/prepare_sdl.sh)")
set(BLT2_CHANNEL "test" CACHE STRING "release channel: test | live (the same switch as app20/CMakeLists.txt)")
set_property(CACHE BLT2_CHANNEL PROPERTY STRINGS test live)
if(NOT BLT2_CHANNEL MATCHES "^(test|live)$")
  message(FATAL_ERROR "BLT2_CHANNEL must be test or live (got '${BLT2_CHANNEL}')")
endif()
option(BLT2_V3_SETUP "v3 public channel: first-run Kurulum (own ROM; built-in FreeBIOS)" ON)
message(STATUS "octoblast: release channel ${BLT2_CHANNEL}, v3 Kurulum ${BLT2_V3_SETUP}")

if(NOT ANDROID)
  message(FATAL_ERROR "android/CMakeLists.txt is the NDK build (android.toolchain.cmake, arm64-v8a); the host builds use app20/")
endif()
if(NOT ANDROID_ABI STREQUAL "arm64-v8a")
  message(FATAL_ERROR "octoblast: only arm64-v8a is built (got ${ANDROID_ABI})")
endif()

# CPU / memory protocol of the project: a cap on parallel compile/link jobs, whoever starts ninja (Gradle runs it with the default)
set(OCTO_JOBS 4 CACHE STRING "ninja job pool size")
set_property(GLOBAL PROPERTY JOB_POOLS octo_pool=${OCTO_JOBS})
set(CMAKE_JOB_POOL_COMPILE octo_pool)
set(CMAKE_JOB_POOL_LINK octo_pool)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/octoblast_checks.cmake)
octoblast_check_inputs(${OCTO_REPO})
if(NOT SDL2_SOURCE_DIR)
  message(FATAL_ERROR "octoblast: pass -DSDL2_SOURCE_DIR=<dir made by android/tools/prepare_sdl.sh>")
endif()
octoblast_check_sdl(${SDL2_SOURCE_DIR})

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# 16 KB page size devices (Android 15+): every shared library of the app is linked with 16 KB segment alignment
set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384")

# ---- SDL2 from source (defines SDL2 and the alias SDL2::SDL2 that app20/CMakeLists.txt looks for) ----------------------------
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(${SDL2_SOURCE_DIR} sdl2 EXCLUDE_FROM_ALL)

# ---- app20's real app, the same CMake as the desktop's (cmake/blt2_app.cmake) -------------------------------------------------
set(BLT2_BUILD_APP ON CACHE BOOL "" FORCE)
set(BLT2_SESSION_STUB OFF CACHE BOOL "" FORCE)
set(BLT2_BUILD_HOST ON CACHE BOOL "" FORCE)
set(BLT2_BUILD_UI_HOST OFF CACHE BOOL "" FORCE)
set(BLT2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BLT2_RENDERER "soft" CACHE STRING "" FORCE)          # the Standart presenter through SDL's GLES renderer (filters: AND-15)
# [AND-ID] the room class: policy lockstep (the desktop room identity) only when soft rendering, the desktop core series = the
# pin and the A64 JIT with fastmem off all hold; otherwise strict (own identity, refused by desktop rooms with REJECT 4)
include(${CMAKE_CURRENT_SOURCE_DIR}/android_room_class.cmake)
set(BLT2_ENGINE_POLICY "${OCTO_ROOM_POLICY}" CACHE STRING "" FORCE)
set(BLT2_VOICE ON CACHE STRING "" FORCE)                   # [AND-10] voice chat on the phone: the desktop host's VoiceHost, device layer src/android_voice.cpp
# the melonDS core's own options, as android/bench (AND-1) builds it
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_LIBSLIRP OFF CACHE BOOL "" FORCE)
add_subdirectory(${OCTO_APP20} app20 EXCLUDE_FROM_ALL)
octoblast_room_class_finish()   # [AND-ID] JIT really in the core for a member; the fm1 test macro to the session
target_compile_options(core PRIVATE -w)   # the upstream core's warnings are not this app's
# bionic has posix_spawn only from API 28 (minSdk is 26): src/android_compat.h, force-included, resolves it at run time
target_compile_options(blt2_app PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/src/android_compat.h)
# [AND-9] the phone hosts LAN rooms the Switch's way (ruling 69 F4): app20/lansrv in the app, on its own thread
# (src/android_lan_host.cpp). An Android app cannot spawn the desktop's blt2-server child, so app/relay_child.cpp (that child
# process) is left out of THIS app's blt2_app and android_lan_host.cpp defines RelayChild::supported() / make_relay_child()
# instead. The room identity's file list is taken from the tree, not from what is compiled: it does not change (lansrv and
# host/switch are outside it, as for the Switch).
get_target_property(_octo_app_src blt2_app SOURCES)
list(FILTER _octo_app_src EXCLUDE REGEX "(^|/)app/relay_child\\.cpp$")
set_property(TARGET blt2_app PROPERTY SOURCES ${_octo_app_src})
file(GLOB OCTO_LANSRV_SOURCES CONFIGURE_DEPENDS ${OCTO_APP20}/lansrv/src/*.cpp)
list(FILTER OCTO_LANSRV_SOURCES EXCLUDE REGEX "/main_lansrv\\.cpp$")
list(SORT OCTO_LANSRV_SOURCES)
add_library(octo_lansrv STATIC ${OCTO_LANSRV_SOURCES} ${OCTO_APP20}/host/switch/lan_host_switch.cpp)
get_target_property(_octo_host_libs blt2_host_desktop INTERFACE_LINK_LIBRARIES)
if(NOT "blt2_voice" IN_LIST _octo_host_libs)   # no voice engine in this app (AND-10 not yet): the hub's wire and crypto here
  target_sources(octo_lansrv PRIVATE ${OCTO_APP20}/voice/wire.cpp ${OCTO_APP20}/voice/crypto.cpp)
else()
  target_link_libraries(octo_lansrv PUBLIC blt2_voice)
endif()
target_include_directories(octo_lansrv PUBLIC ${OCTO_APP20}/lansrv/src ${OCTO_APP20})
# floating point as lansrv's own build (the automatic-L replay rounds exactly as the Rust crate)
target_compile_options(octo_lansrv PRIVATE -ffp-contract=off -fno-fast-math -Wno-unused-parameter
                       -include ${CMAKE_CURRENT_SOURCE_DIR}/src/android_compat.h)   # getentropy below API 28
set_target_properties(octo_lansrv PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(octo_lansrv PUBLIC blt2_wmnet blt2_app)

# imgui_impl_opengl3 (in blt2_imgui_sdl; only the GL present mode uses it, which Android does not open yet: AND-15) picks
# OpenGL ES 3 on Android and calls it directly
target_link_libraries(blt2_imgui_sdl PUBLIC GLESv3)

# ---- libmain.so: main_desktop.cpp (renamed) behind src/android_main.cpp ----------------------------------------------------------
set(OCTO_DESKTOP_MAIN ${OCTO_APP20}/host/desktop/main_desktop.cpp)
# main_desktop's main() is renamed (SDL_MAIN_HANDLED keeps SDL.h from turning it into SDL_main); android_main.cpp has SDL_main
set_source_files_properties(${OCTO_DESKTOP_MAIN} PROPERTIES COMPILE_DEFINITIONS "SDL_MAIN_HANDLED=1;main=blt2_desktop_main")
add_library(main SHARED ${OCTO_DESKTOP_MAIN} ${CMAKE_CURRENT_SOURCE_DIR}/src/android_main.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_file_dialog.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_share.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_gallery.cpp   # [3.7 P-GALERI] finished videos: the gallery, Movies/Octoblast
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_own_key.cpp   # [3.7 Z-ANAHTAR] the player's own Claude key
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_clip_writer.cpp   # [3.7 P-KLIP] the replay clip: MediaCodec H.264 + AAC, MediaMuxer
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_keyboard.cpp   # AND-7: Kurulum's picker (defines host/desktop/file_dialog.h)
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_net.cpp   # AND-8: the room's Wi-Fi lock, the LAN list's MulticastLock, the LAN link
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_lan_host.cpp   # AND-9: the in-process LAN server as the app's relay child
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_inet_host.cpp   # [3.7 Y-ANDKUR] internet rooms: AppConfig::console_inet_host
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_lifecycle.cpp   # AND-11: the background (save, session marker, the UI's policy)
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_voice.cpp   # AND-10: the microphone (AAudio) under the unchanged shared voice host
            ${CMAKE_CURRENT_SOURCE_DIR}/src/voice_mic_session.cpp   # AND-10: its permission / background / retry rules (host-tested)
            ${CMAKE_CURRENT_SOURCE_DIR}/src/android_audio_out.cpp   # AND-SES-1: every playback device on ONE shared SDL output
            ${CMAKE_CURRENT_SOURCE_DIR}/src/audio_out_mux.cpp)   # AND-SES-1: its mixer and device rules (host-tested)
target_include_directories(main PRIVATE ${OCTO_APP20})
# [3.7 Y-ANDKUR] the phone creates internet rooms on the dedicated server, as the Switch (BLT2_SWITCH_INET_HOST) and the PS4
# (PS4_INET_HOST) do (ruling 69 F3; feature parity, Açık İşler O-024). OFF = joins only (the old Android behaviour).
option(BLT2_ANDROID_INET_HOST "the phone may create internet rooms (AppConfig::console_inet_host)" ON)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/android_inet_host.cpp APPEND PROPERTY COMPILE_DEFINITIONS
             "BLT2_ANDROID_INET_HOST=$<BOOL:${BLT2_ANDROID_INET_HOST}>")
message(STATUS "octoblast: internet hosting BLT2_ANDROID_INET_HOST=${BLT2_ANDROID_INET_HOST}")
# [3.7 P-YEREL-PARTI] the Party match's server recording (app20/lansrv/src/party_rec.h, in octo_lansrv; glue in host/common/app_config_fill.h)
target_compile_definitions(main PRIVATE BLT2_PARTY_REC=1)
target_link_libraries(main PRIVATE octo_lansrv blt2_host_desktop blt2_session blt2_app blt2_ui blt2_imgui_sdl blt2_channel SDL2 log android aaudio
                      mediandk)   # [3.7 P-KLIP] libmediandk: the clip's encoders and muxer (android_clip_writer.cpp)
target_link_options(main PRIVATE -Wl,-z,max-page-size=16384)
# [AND-10] the capture device layer is a link-time interposer under the unchanged shared voice host (src/android_voice.cpp): the host's
# SDL_OpenAudioDevice / SDL_CloseAudioDevice / SDL_PauseAudioDevice / SDL_GetNumAudioDevices references in libmain go to __wrap_* (capture only; every playback
# device and everything else passes to SDL's own functions through __real_*). SDL's own library is not touched.
target_link_options(main PRIVATE -Wl,--wrap=SDL_OpenAudioDevice -Wl,--wrap=SDL_CloseAudioDevice -Wl,--wrap=SDL_PauseAudioDevice -Wl,--wrap=SDL_GetNumAudioDevices)
# [AND-SES-1] ... and every PLAYBACK device is a client of one shared SDL output (src/android_audio_out.cpp, src/audio_out_mux.cpp): SDL on
# Android opens one output at a time, so the game, the voice room output and the menu sounds are mixed into it; the session's
# SDL_LockAudioDevice / SDL_UnlockAudioDevice of its client id go to the mux as well (SDL's own ids pass through).
target_link_options(main PRIVATE -Wl,--wrap=SDL_LockAudioDevice -Wl,--wrap=SDL_UnlockAudioDevice)
# [AND-KAPANIS, H-113] the app's SDL_Quit / SDL_QuitSubSystem go through src/android_audio_out.cpp first: the shared output's helper is
# stopped and its device closed ONCE before SDL_AudioQuit would close it (a second close of one device aborted the app while closing).
target_link_options(main PRIVATE -Wl,--wrap=SDL_Quit -Wl,--wrap=SDL_QuitSubSystem)
# [AND-ID] the room-class decision in the start log (android_main.cpp); android/ is outside every identity file list
string(REPLACE "\"" "'" _octo_note "${OCTO_ROOM_NOTE}")
string(REPLACE ";" "," _octo_note "${_octo_note}")   # a COMPILE_DEFINITIONS value is a list
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/src/android_main.cpp PROPERTIES COMPILE_DEFINITIONS
                            "OCTO_ROOM_CLASS_NOTE=\"${_octo_note}\"")
