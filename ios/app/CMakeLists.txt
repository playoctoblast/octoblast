# ios/app/CMakeLists.txt -- IOS-1 (docs/v35/IOS-1.md): the Octoblast iPad/iPhone app, first build. Mirrors android/CMakeLists.txt.
#
#   cmake -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
#         -DSDL2_SOURCE_DIR=<dir made by android/tools/prepare_sdl.sh> -DBLT2_CHANNEL=test ...      (ios/app/build.sh does it all)
#
#   SDL2          SDL2 2.32.10 from the approved source archive (the one the Android build extracts; -DSDL2_SOURCE_DIR), built
#                 STATIC for iOS (SDL has no shared build there). Nothing of SDL is committed, nothing is downloaded.
#   octoblast     the app bundle: app20's REAL app (the same CMake as the desktop's and Android's, cmake/blt2_app.cmake, added as
#                 a subdirectory: the melonDS core 906e9eb + wp2/patches WITHOUT the JIT, the frozen wp2/net_src layer, session,
#                 app, ui, present) + the desktop host (host/desktop, whose main_desktop.cpp is renamed blt2_desktop_main as on
#                 Android) behind src/ios_main.mm (SDL_main: log file, bundle assets, the Documents folder as data folder, the
#                 TEST channel's test environment file, the SDL hints of a touch device).
#
# TEST and live are two apps: bundle id org.octoblast.app.test / org.octoblast.app, display name "Octoblast TEST" / "Octoblast".
# Each has its own sandbox, so its own data folder (the app's Documents, which the Files app shows: owner answer s64). The lobby port
# of the TEST channel is app20's own (26790; the live channel's is 26700), so a TEST build can never reach the live line.
# ios/ is outside every room identity file list: the room identity of this app is app20's static identity (the same files).
cmake_minimum_required(VERSION 3.16)
project(octoblast_ios C CXX OBJCXX)

get_filename_component(OCTO_REPO "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(OCTO_APP20 ${OCTO_REPO}/app20)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  message(FATAL_ERROR "ios/app/CMakeLists.txt is the iOS build (-DCMAKE_SYSTEM_NAME=iOS, -G Xcode); the host builds use app20/")
endif()
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
  message(FATAL_ERROR "octoblast: only arm64 is built (got '${CMAKE_OSX_ARCHITECTURES}')")
endif()

set(SDL2_SOURCE_DIR "" CACHE PATH "SDL2 2.32.10 source tree (android/tools/prepare_sdl.sh)")
set(BLT2_CHANNEL "test" CACHE STRING "release channel: test | live (the same switch as app20/CMakeLists.txt)")
set_property(CACHE BLT2_CHANNEL PROPERTY STRINGS test live)
if(NOT BLT2_CHANNEL MATCHES "^(test|live)$")
  message(FATAL_ERROR "BLT2_CHANNEL must be test or live (got '${BLT2_CHANNEL}')")
endif()
option(BLT2_V3_SETUP "v3 public channel: first-run Kurulum (own ROM; built-in FreeBIOS)" ON)
# the signing team is given on the command line by ios/app/build.sh (read from the login keychain); never committed
set(OCTO_TEAM "" CACHE STRING "DEVELOPMENT_TEAM for automatic signing")
set(OCTO_VERSION "3.7.0" CACHE STRING "CFBundleShortVersionString")   # [VERS-37]
set(OCTO_BUILD "3700" CACHE STRING "CFBundleVersion")   # [VERS-37] grows with every release (an installed build must never be higher)
message(STATUS "octoblast: release channel ${BLT2_CHANNEL}, v3 Kurulum ${BLT2_V3_SETUP}")

if(BLT2_CHANNEL STREQUAL "live")
  set(OCTO_BUNDLE_ID "org.octoblast.app")
  set(OCTO_APP_NAME "Octoblast")
else()
  set(OCTO_BUNDLE_ID "org.octoblast.app.test")
  set(OCTO_APP_NAME "Octoblast TEST")
endif()
set(OCTO_EXE "octoblast")
# the Local Network permission texts (ruling 424; the prompt the first LAN action shows)
set(OCTO_LOCALNET_EN "Octoblast uses your local network to find rooms on the same Wi-Fi and to play games with your friends.")
set(OCTO_LOCALNET_TR "Octoblast, aynı Wi-Fi ağındaki odaları bulmak ve arkadaşlarınla oyun oynamak için yerel ağını kullanır.")
# Q-IOS3: the microphone permission; the text also names the Settings test (Y-045, ruling 424)
set(OCTO_MIC_EN "The microphone is used for voice chat: in a room while you hold push-to-talk (or with Always on), and while you test it in Settings. Nothing is recorded.")
set(OCTO_MIC_TR "Sesli sohbet için mikrofon kullanılır: bir odadayken bas-konuş tuşuna basınca (ya da Hep açık seçildiyse) ve Ayarlar'da mikrofonu denerken açılır. Ses kaydedilmez.")
# Q-IOS4 (ruling 424), P-GALERI: a finished video goes to Photos (add only; the app never reads the photo library)
# [3.7 P-GALERI2] every finished video is saved, not only a shared one (ruling 435); this text is approved: ruling 436
set(OCTO_PHOTOS_EN "Only to save a video you make in Octoblast to Photos. Octoblast never looks at your photos.")
set(OCTO_PHOTOS_TR "Yalnızca Octoblast'ta yaptığın videoyu Fotoğraflar'a kaydetmek için. Octoblast fotoğraflarına bakmaz.")

# CPU / memory protocol of the project: one build tree at a time, at most -j8 (build.sh passes -jobs)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# the same input guards the other targets have, run at configure time: every hash of wp2/NET_SRC_SHA256.txt, the R1 replay hook
# (nds_wm_ds_replay_begin) in wm_ds_hle.cpp, the phase-5a freeze list when present, and the SDL2 archive stamp
include(${OCTO_REPO}/android/cmake/octoblast_checks.cmake)
octoblast_check_inputs(${OCTO_REPO})
if(NOT SDL2_SOURCE_DIR)
  message(FATAL_ERROR "octoblast: pass -DSDL2_SOURCE_DIR=<dir made by android/tools/prepare_sdl.sh>")
endif()
octoblast_check_sdl(${SDL2_SOURCE_DIR})

# [3.7 S-PAKET] no build machine path in the program (SEC-7; v3_audit.py BUILD-PATH): every __FILE__ of SDL, the core, teakra, app20 and ios/ is
# mapped. Here and not in make_ipa.sh, so every iOS build has it; before the first add_subdirectory, so every target gets it (C, C++, ObjC, ObjC++).
add_compile_options("-ffile-prefix-map=${OCTO_REPO}/=/src/" "-ffile-prefix-map=${CMAKE_BINARY_DIR}/=/build/" "-ffile-prefix-map=${SDL2_SOURCE_DIR}/=/sdl/")

# ---- SDL2 from source: static, no HIDAPI (its iOS driver is CoreBluetooth: a Bluetooth permission and usage text; pads come
#      through the GameController framework, SDL's MFi driver), no test lib, no install. SDL's CMake makes SDL2::SDL2 an alias of
#      SDL2-static, which app20/CMakeLists.txt looks for ---------------------------------------------------------------------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
add_subdirectory(${SDL2_SOURCE_DIR} sdl2 EXCLUDE_FROM_ALL)
# Q-IOS1: the touch buttons are an SDL virtual game controller (host_loop.cpp touch_pad_sync). SDL's CMake ties the virtual driver to
# HIDAPI, which stays off here, so the driver is added by hand; without it the buttons are drawn but press nothing. build.sh checks it.
file(GLOB OCTO_SDL_VIRTUAL ${SDL2_SOURCE_DIR}/src/joystick/virtual/*.c)
target_sources(SDL2-static PRIVATE ${OCTO_SDL_VIRTUAL})
# Q-IOS5: SDL's window takes an OpenGL ES view for the display filters (needs SDL's own headers)
target_sources(SDL2-static PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/ios_sdl_window.c)
target_include_directories(SDL2-static PRIVATE ${SDL2_SOURCE_DIR}/src)
target_compile_definitions(SDL2-static PRIVATE SDL_JOYSTICK_VIRTUAL=1)

# ---- app20's real app, the same CMake as the desktop's (cmake/blt2_app.cmake; IOS-OS: ENABLE_JIT forced OFF for iOS) ----------------
set(BLT2_BUILD_APP ON CACHE BOOL "" FORCE)
set(BLT2_SESSION_STUB OFF CACHE BOOL "" FORCE)
set(BLT2_BUILD_HOST ON CACHE BOOL "" FORCE)
set(BLT2_BUILD_UI_HOST OFF CACHE BOOL "" FORCE)
set(BLT2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BLT2_RENDERER "soft" CACHE STRING "" FORCE)           # the Standart presenter through SDL's renderer (Metal on iOS)
set(BLT2_ENGINE_POLICY "lockstep" CACHE STRING "" FORCE)
set(BLT2_VOICE ON CACHE STRING "" FORCE)                    # Q-IOS3: voice chat, the desktop host's VoiceHost over src/ios_voice.mm
set(ENABLE_JIT OFF CACHE BOOL "" FORCE)                     # no executable memory for an app (blt2_app.cmake does it too)
set(ENABLE_JIT_PROFILING OFF CACHE BOOL "" FORCE)
set(USE_SYSTEM_LIBSLIRP OFF CACHE BOOL "" FORCE)
add_compile_options("-Werror=unguarded-availability")   # [3.7 S-IOS17] a name newer than the minimum iOS stops the build (everything below; not SDL, above)
add_subdirectory(${OCTO_APP20} app20 EXCLUDE_FROM_ALL)
target_compile_options(core PRIVATE -w)   # the upstream core's warnings are not this app's

# ---- Q-IOS2: LAN rooms, Android's way (android/CMakeLists.txt AND-9): app20/lansrv inside the app; app/relay_child.cpp (the desktop's child
# process) is left out and src/ios_lan_host.mm defines its functions. The room identity's file list comes from the tree: unchanged by this.
get_target_property(_octo_app_src blt2_app SOURCES)
list(FILTER _octo_app_src EXCLUDE REGEX "(^|/)app/relay_child\\.cpp$")
set_property(TARGET blt2_app PROPERTY SOURCES ${_octo_app_src})
file(GLOB OCTO_LANSRV_SOURCES CONFIGURE_DEPENDS ${OCTO_APP20}/lansrv/src/*.cpp)
list(FILTER OCTO_LANSRV_SOURCES EXCLUDE REGEX "/main_lansrv\\.cpp$")
list(SORT OCTO_LANSRV_SOURCES)
add_library(octo_lansrv STATIC ${OCTO_LANSRV_SOURCES} ${OCTO_APP20}/host/switch/lan_host_switch.cpp)
target_include_directories(octo_lansrv PUBLIC ${OCTO_APP20}/lansrv/src ${OCTO_APP20})
target_compile_options(octo_lansrv PRIVATE -ffp-contract=off -fno-fast-math -Wno-unused-parameter)   # floating point as lansrv's own build
set_target_properties(octo_lansrv PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
target_link_libraries(octo_lansrv PUBLIC blt2_wmnet blt2_app blt2_voice)   # blt2_voice: the voice hub's wire and crypto

# ---- Q-IOS4: the videos (clip, «Video oluştur», «Maç özeti»): the Mac's AVFoundation / VideoToolbox writer (app20/host/macos/video_writer_macos.mm,
# H.264 + AAC, the device's own encoder; «Videoya çevir» in H.264 too: ruling 419) replaces video_writer_none.cpp, as on the Mac
get_target_property(_octo_host_src blt2_host_desktop SOURCES)
list(FILTER _octo_host_src EXCLUDE REGEX "(^|/)host/desktop/video_writer_none\\.cpp$")
set_property(TARGET blt2_host_desktop PROPERTY SOURCES ${_octo_host_src})
set_source_files_properties(${OCTO_APP20}/host/macos/video_writer_macos.mm TARGET_DIRECTORY blt2_host_desktop PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_sources(blt2_host_desktop PRIVATE ${OCTO_APP20}/host/macos/video_writer_macos.mm)
target_link_libraries(blt2_host_desktop PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox")

# ---- Q-IOS1: seams of the shared code that iOS answers by itself, without an edit of a room identity input ---------------------------
# Q-IOS5 (O-049, H-101): the display filters' present mode stays on (BLT2_PRESENT_GL=1 as on every platform): an OpenGL ES 3.0 view in SDL's one
# window, as on Android (host/desktop/sdl_host.h BLT2_GL_SAME_WINDOW). Standart keeps SDL's Metal renderer.
# one sound output for the game, the voice room and the menu sounds (src/ios_audio.mm): the app's SDL audio calls go to the shared
# output of the phones; Apple's linker has no --wrap, so the names are changed at compile time
set(OCTO_AUDIO_RENAME)
foreach(_f OpenAudioDevice CloseAudioDevice PauseAudioDevice GetNumAudioDevices LockAudioDevice UnlockAudioDevice Quit QuitSubSystem)
  list(APPEND OCTO_AUDIO_RENAME "SDL_${_f}=__wrap_SDL_${_f}")
endforeach()
target_compile_definitions(blt2_session PRIVATE ${OCTO_AUDIO_RENAME})
target_compile_definitions(blt2_host_desktop PRIVATE ${OCTO_AUDIO_RENAME})
# the UI lifts the edited field over the keyboard itself; SDL must not move the whole view as well (src/ios_keyboard.mm)
target_compile_definitions(blt2_imgui_sdl PRIVATE SDL_SetTextInputRect=octo_ignore_text_input_rect)

# ---- the app: main_desktop.cpp (renamed) behind src/ios_main.mm ----------------------------------------------------------------------
set(OCTO_DESKTOP_MAIN ${OCTO_APP20}/host/desktop/main_desktop.cpp)
# main_desktop's main() is renamed (SDL_MAIN_HANDLED keeps SDL.h from turning it into SDL_main); ios_main.mm has SDL_main
set_source_files_properties(${OCTO_DESKTOP_MAIN} PROPERTIES COMPILE_DEFINITIONS "SDL_MAIN_HANDLED=1;main=blt2_desktop_main;${OCTO_AUDIO_RENAME}")
set(OCTO_IOS_SOURCES)
foreach(_f ios_main ios_files ios_lifecycle ios_keyboard ios_screen ios_audio ios_voice ios_input ios_lan_host ios_photos ios_pads ios_fake_pads)
  list(APPEND OCTO_IOS_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/${_f}.mm)
endforeach()
set_source_files_properties(${OCTO_IOS_SOURCES} PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
# the phones' shared output, as it is: its "real" device is SDL's own through ios_audio.mm
set(OCTO_AUDIO_OUT ${OCTO_REPO}/android/src/android_audio_out.cpp ${OCTO_REPO}/android/src/audio_out_mux.cpp)
set_source_files_properties(${OCTO_REPO}/android/src/android_audio_out.cpp PROPERTIES COMPILE_DEFINITIONS
  "OCTO_AUDIO_LOG_TAG=\"[ios]\";__real_SDL_OpenAudioDevice=octo_ios_real_open;__real_SDL_CloseAudioDevice=octo_ios_real_close;__real_SDL_PauseAudioDevice=octo_ios_real_pause;__real_SDL_LockAudioDevice=SDL_LockAudioDevice;__real_SDL_UnlockAudioDevice=SDL_UnlockAudioDevice;__real_SDL_Quit=SDL_Quit;__real_SDL_QuitSubSystem=SDL_QuitSubSystem;SDL_GetAudioDeviceStatus=octo_ios_real_status")

# bundle resources: the UI's fonts and background (the host reads real files: --assets <bundle>/assets), the localized
# Local Network text
set(OCTO_RES_DIR ${CMAKE_CURRENT_BINARY_DIR}/res)
file(MAKE_DIRECTORY ${OCTO_RES_DIR}/tr.lproj ${OCTO_RES_DIR}/en.lproj)
file(WRITE ${OCTO_RES_DIR}/tr.lproj/InfoPlist.strings
     "\"NSLocalNetworkUsageDescription\" = \"${OCTO_LOCALNET_TR}\";\n\"NSMicrophoneUsageDescription\" = \"${OCTO_MIC_TR}\";\n\"NSPhotoLibraryAddUsageDescription\" = \"${OCTO_PHOTOS_TR}\";\n")
file(WRITE ${OCTO_RES_DIR}/en.lproj/InfoPlist.strings
     "\"NSLocalNetworkUsageDescription\" = \"${OCTO_LOCALNET_EN}\";\n\"NSMicrophoneUsageDescription\" = \"${OCTO_MIC_EN}\";\n\"NSPhotoLibraryAddUsageDescription\" = \"${OCTO_PHOTOS_EN}\";\n")
set(OCTO_RESOURCES ${OCTO_RES_DIR}/tr.lproj/InfoPlist.strings ${OCTO_RES_DIR}/en.lproj/InfoPlist.strings)
set_source_files_properties(${OCTO_RES_DIR}/tr.lproj/InfoPlist.strings PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
set_source_files_properties(${OCTO_RES_DIR}/en.lproj/InfoPlist.strings PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
file(GLOB OCTO_FONTS ${OCTO_APP20}/assets/fonts/*.ttf)
list(SORT OCTO_FONTS)
set_source_files_properties(${OCTO_FONTS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/assets/fonts)
set_source_files_properties(${OCTO_APP20}/assets/background.png PROPERTIES MACOSX_PACKAGE_LOCATION Resources/assets)
list(APPEND OCTO_RESOURCES ${OCTO_FONTS} ${OCTO_APP20}/assets/background.png)
# Q-IOSIKON: the app icon, one 1024 px picture (tools/pkg/make_icons.sh makes it). Xcode compiles the catalogue (Assets.car and the loose PNGs) and
# adds CFBundleIcons / CFBundleIcons~ipad to the final Info.plist, for ASSETCATALOG_COMPILER_APPICON_NAME below. icon_check.py looks at the result.
# ENABLE_ONLY_ACTIVE_RESOURCES NO below: a build for one device (build.sh with OCTO_DEVICES, the signed path) would otherwise keep only that device's
# icon (iPhone or iPad), while the one app is installed on every device.
set(OCTO_ICONS ${CMAKE_CURRENT_SOURCE_DIR}/Assets.xcassets)
set_source_files_properties(${OCTO_ICONS} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
list(APPEND OCTO_RESOURCES ${OCTO_ICONS})

# [3.7 V-LISANS, S-PAKET] LICENSES/ in the bundle: the GPL text, the notices, the source address (make_ipa.sh verifies it)
set(OCTO_LICENCE_DIR ${CMAKE_CURRENT_BINARY_DIR}/LICENSES)
execute_process(COMMAND python3 -I ${OCTO_REPO}/tools/licences/licences.py stage ios ${OCTO_LICENCE_DIR}
                        --name ${OCTO_APP_NAME} --version ${OCTO_VERSION} --strict RESULT_VARIABLE _lic_rc)
if(NOT _lic_rc EQUAL 0)
  message(FATAL_ERROR "the licence folder could not be made (tools/licences/licences.py)")
endif()
file(GLOB OCTO_LICENCES ${OCTO_LICENCE_DIR}/*.txt)
list(SORT OCTO_LICENCES)
set_source_files_properties(${OCTO_LICENCES} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/LICENSES)
list(APPEND OCTO_RESOURCES ${OCTO_LICENCES})

set(_plist ${CMAKE_CURRENT_BINARY_DIR}/Info.plist)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in ${_plist} @ONLY)

add_executable(octoblast MACOSX_BUNDLE ${OCTO_DESKTOP_MAIN} ${OCTO_IOS_SOURCES} ${CMAKE_CURRENT_SOURCE_DIR}/src/setup_stage.cpp
               ${OCTO_AUDIO_OUT} ${OCTO_REPO}/android/src/voice_mic_session.cpp ${OCTO_RESOURCES})   # Q-IOS3: the phones' microphone rules, as they are
target_include_directories(octoblast PRIVATE ${OCTO_APP20} ${OCTO_REPO})
target_compile_definitions(octoblast PRIVATE BLT2_PARTY_REC=1)   # Q-IOS2: a Party match's server recording and the LAN room's cast (octo_lansrv)
target_link_libraries(octoblast PRIVATE octo_lansrv blt2_host_desktop blt2_session blt2_app blt2_ui blt2_imgui_sdl blt2_channel SDL2::SDL2main SDL2::SDL2
                      "-framework UIKit" "-framework Foundation" "-framework AVFoundation" "-framework AudioToolbox" "-framework GameController" "-framework UniformTypeIdentifiers" "-framework Photos")
set_target_properties(octoblast PROPERTIES
    OUTPUT_NAME ${OCTO_EXE}
    MACOSX_BUNDLE_INFO_PLIST ${_plist}
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${OCTO_BUNDLE_ID}
    XCODE_ATTRIBUTE_PRODUCT_NAME ${OCTO_EXE}
    XCODE_ATTRIBUTE_INFOPLIST_FILE ${_plist}
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon
    XCODE_ATTRIBUTE_ENABLE_ONLY_ACTIVE_RESOURCES NO
    XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET ${CMAKE_OSX_DEPLOYMENT_TARGET}
    XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
    XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development"
    XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${OCTO_TEAM}"
    XCODE_ATTRIBUTE_ENABLE_BITCODE NO
    XCODE_ATTRIBUTE_GCC_OPTIMIZATION_LEVEL 3
    XCODE_ATTRIBUTE_ONLY_ACTIVE_ARCH NO
    XCODE_ATTRIBUTE_DEAD_CODE_STRIPPING YES)
