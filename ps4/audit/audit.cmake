# ps4/audit/audit.cmake -- PS4-1 compile audit: the shared code compiled unchanged against the OpenOrbis sysroot.
# Mirrors the include paths and definitions of app20/cmake/blt2_app.cmake (blt2_session) and app20/CMakeLists.txt
# (blt2_app, blt2_ui, blt2_imgui). Objects only: nothing is linked here (ps4/tools/audit_link.sh lists the missing symbols).
set(_A ${PS4_REPO}/app20)
set(_W ${PS4_REPO}/wp2)
if(NOT PS4_CORE_SRC OR NOT EXISTS ${PS4_CORE_SRC}/NDS.h)
  message(FATAL_ERROR "PS4_CORE_SRC must be melonDS-2.0/src of the checkout")
endif()
if(NOT EXISTS ${PS4_IDENTITY_DIR}/blt2_static_identity.h)
  message(FATAL_ERROR "PS4_IDENTITY_DIR must hold blt2_static_identity.h (cmake --build <desktop build> --target blt2_app_static_identity)")
endif()

# the channel of the desktop test build (BLT2_CHANNEL=test, BLT2_V3_SETUP=ON); definitions only
set(_chan BLT2_V3_SETUP=1)

# ImGui core, as blt2_imgui
set(_imgui ${_A}/third_party/imgui)
add_library(ps4a_imgui OBJECT ${_imgui}/imgui.cpp ${_imgui}/imgui_draw.cpp ${_imgui}/imgui_tables.cpp ${_imgui}/imgui_widgets.cpp)
target_include_directories(ps4a_imgui PUBLIC ${_imgui})
target_compile_definitions(ps4a_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_OBSOLETE_FUNCTIONS
    IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS)
target_compile_options(ps4a_imgui PRIVATE -w)

# wp2/net_src: the network layer (frozen) incl. the three Nintendo-derived local files
set(_N ${_W}/net_src)
add_library(ps4a_wmnet OBJECT ${_N}/wm_net.cpp ${_N}/wm_net_codec.cpp ${_N}/wm_net_crypto.cpp ${_N}/wm_net_impair.cpp
    ${_N}/wm_net_link.cpp)
target_include_directories(ps4a_wmnet PUBLIC ${_N})

# app20/session (C++20), without the cloud stub and the GL entry points (as blt2_session)
file(GLOB _sess CONFIGURE_DEPENDS ${_A}/session/*.cpp)
list(FILTER _sess EXCLUDE REGEX "session_stub\\.cpp$")
list(FILTER _sess EXCLUDE REGEX "/gl_api\\.cpp$")
add_library(ps4a_session OBJECT ${_sess} ${_N}/wm_hle.cpp ${_N}/wm_ds_hle.cpp ${_N}/sha1.cpp)
target_include_directories(ps4a_session PRIVATE ${_W}/shim ${_N} ${_A}/session ${PS4_CORE_SRC} ${PS4_IDENTITY_DIR})
target_include_directories(ps4a_session PUBLIC ${_A})
target_compile_definitions(ps4a_session PRIVATE BLT2_ENGINE_POLICY_LOCKSTEP=1 BLT2_IDENTITY_SCOPE="R" BLT2_LAYERC_REPLAY=1 ${_chan})
target_include_directories(ps4a_session PRIVATE ${PS4_SDL_PREFIX}/include/SDL2)

# app20/app and app20/app/replay (C++17, no UI, no emulator, no SDL), with the vendored zstd and its header
file(GLOB_RECURSE _app CONFIGURE_DEPENDS ${_A}/app/*.cpp)
add_library(ps4a_app OBJECT ${_app})
target_include_directories(ps4a_app PUBLIC ${_A} ${_A}/third_party/zstd)
target_compile_definitions(ps4a_app PRIVATE ${_chan})
set_target_properties(ps4a_app PROPERTIES CXX_STANDARD 17)
add_library(ps4a_zstd OBJECT ${_A}/third_party/zstd/zstd.c)
target_include_directories(ps4a_zstd PUBLIC ${_A}/third_party/zstd)
target_compile_options(ps4a_zstd PRIVATE -w)

# app20/ui (C++17) on ImGui
file(GLOB_RECURSE _ui CONFIGURE_DEPENDS ${_A}/ui/*.cpp)
add_library(ps4a_ui OBJECT ${_ui})
target_include_directories(ps4a_ui PUBLIC ${_A} ${_imgui})
target_compile_definitions(ps4a_ui PRIVATE ${_chan})
set_target_properties(ps4a_ui PROPERTIES CXX_STANDARD 17)

add_custom_target(ps4_audit DEPENDS ps4a_imgui ps4a_wmnet ps4a_session ps4a_app ps4a_zstd ps4a_ui)
