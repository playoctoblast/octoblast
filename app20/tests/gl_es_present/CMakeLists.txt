# app20/tests/gl_es_present -- the DS presenter and the Switch host's GL set-up on desktop GL 3.3 core vs OpenGL ES 3.x
# (SW-2D S2 on the Switch, docs/SW2D_S2_SWITCH.md). A project of its own, so it runs without touching app20/CMakeLists.txt:
#
#   tools/repo/fetch_core.sh --gl                      # the core tree's glad (melonDS-2.0-gl/src/frontend/glad)
#   cmake -S app20/tests/gl_es_present -B build-gl-es -G Ninja && cmake --build build-gl-es && ctest --test-dir build-gl-es
#
# Needs SDL2 with the "offscreen" video driver (SDL >= 2.0.22, EGL) and a Mesa EGL with desktop GL 3.3 core and
# OpenGL ES 3.x (llvmpipe has both); no X server. The renders are compared pixel for pixel (ctest gl_es_compare).
cmake_minimum_required(VERSION 3.16)
project(blt2_gl_es_present LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

get_filename_component(BLT2_APP20_DIR "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
get_filename_component(BLT2_REPO_ROOT "${BLT2_APP20_DIR}/.." ABSOLUTE)
set(BLT2_IMGUI_DIR "${BLT2_APP20_DIR}/third_party/imgui")
set(BLT2_GL_CORE_SRC "${BLT2_REPO_ROOT}/melonDS-2.0-gl/src" CACHE PATH
    "src/ of a GL core tree (tools/repo/fetch_core.sh --gl): its frontend/glad is the Switch host's GL loader")
if(NOT EXISTS "${BLT2_GL_CORE_SRC}/frontend/glad/glad.c")
  message(FATAL_ERROR "gl_es_present needs the GL core tree's glad at ${BLT2_GL_CORE_SRC}/frontend/glad: run tools/repo/fetch_core.sh --gl")
endif()

find_package(SDL2 REQUIRED)
if(TARGET SDL2::SDL2)
  set(_sdl SDL2::SDL2)
else()
  add_library(blt2_t_sdl2 INTERFACE)
  target_include_directories(blt2_t_sdl2 INTERFACE ${SDL2_INCLUDE_DIRS})
  target_link_libraries(blt2_t_sdl2 INTERFACE ${SDL2_LIBRARIES})
  set(_sdl blt2_t_sdl2)
endif()

# the core tree's glad, as the Switch build compiles it (host/switch/CMakeLists.txt blt2_sw_glad)
add_library(blt2_t_glad STATIC "${BLT2_GL_CORE_SRC}/frontend/glad/glad.c")
target_include_directories(blt2_t_glad PUBLIC "${BLT2_GL_CORE_SRC}")
target_link_libraries(blt2_t_glad PUBLIC ${CMAKE_DL_LIBS})

# Dear ImGui + imgui_impl_sdl2 + imgui_impl_opengl3 with the Switch's flags: IMGUI_IMPL_OPENGL_LOADER_CUSTOM over the
# core's glad (force-included), one build for desktop GL and ES contexts (the backend reads the profile at run time)
add_library(blt2_t_imgui STATIC
  "${BLT2_IMGUI_DIR}/imgui.cpp" "${BLT2_IMGUI_DIR}/imgui_draw.cpp" "${BLT2_IMGUI_DIR}/imgui_tables.cpp"
  "${BLT2_IMGUI_DIR}/imgui_widgets.cpp" "${BLT2_IMGUI_DIR}/backends/imgui_impl_sdl2.cpp"
  "${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp")
target_include_directories(blt2_t_imgui PUBLIC "${BLT2_IMGUI_DIR}" "${BLT2_IMGUI_DIR}/backends")
target_compile_definitions(blt2_t_imgui PUBLIC IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS
                           IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
target_compile_definitions(blt2_t_imgui PRIVATE IMGUI_IMPL_OPENGL_LOADER_CUSTOM)
set_source_files_properties("${BLT2_IMGUI_DIR}/backends/imgui_impl_opengl3.cpp" PROPERTIES
  COMPILE_OPTIONS "-include;frontend/glad/glad.h")
target_link_libraries(blt2_t_imgui PUBLIC blt2_t_glad ${_sdl})
target_compile_options(blt2_t_imgui PRIVATE -w)

add_executable(gl_es_present_test
  gl_es_present_test.cpp
  "${BLT2_APP20_DIR}/host/desktop/gl_present.cpp"
  "${BLT2_APP20_DIR}/host/switch/switch_gl.cpp"
  "${BLT2_APP20_DIR}/host/switch/sw2d_perf.cpp"
  "${BLT2_APP20_DIR}/session/gl_api.cpp")
target_include_directories(gl_es_present_test PRIVATE "${BLT2_APP20_DIR}")
target_compile_definitions(gl_es_present_test PRIVATE BLT2_RENDERER_GL=1)
target_compile_options(gl_es_present_test PRIVATE -Wall -Wextra)
target_link_libraries(gl_es_present_test PRIVATE blt2_t_imgui blt2_t_glad ${_sdl})

enable_testing()
set(_env "SDL_VIDEODRIVER=offscreen")
add_test(NAME gl_es_perf_unit COMMAND gl_es_present_test perf_unit)
add_test(NAME gl_es_render_core COMMAND gl_es_present_test render core ${CMAKE_CURRENT_BINARY_DIR}/render_core.bin)
add_test(NAME gl_es_render_es COMMAND gl_es_present_test render es ${CMAKE_CURRENT_BINARY_DIR}/render_es.bin)
add_test(NAME gl_es_compare COMMAND gl_es_present_test compare ${CMAKE_CURRENT_BINARY_DIR}/render_core.bin
                                                              ${CMAKE_CURRENT_BINARY_DIR}/render_es.bin)
set_tests_properties(gl_es_render_core gl_es_render_es PROPERTIES ENVIRONMENT "${_env}" FIXTURES_SETUP gl_es_renders)
set_tests_properties(gl_es_compare PROPERTIES FIXTURES_REQUIRED gl_es_renders)
