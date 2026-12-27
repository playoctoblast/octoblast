# app20/cmake/blt2_ui_hooks.cmake -- [KUCUK-TEMIZLIK 2, REV-4 of ANAHTAR-KARNE] the UI's test-hook strings (UiState::bahis_texts; ui/ctx.h
# BLT2_TEST_TEXT) exist only for tests/ui_host. They must not be built into release packaging: the strings were made on every frame
# there and sat in the binary.
#
#   BLT2_UI_TEST_HOOKS = AUTO (default) | ON | OFF           (cache string)
#     AUTO: ON when this build system builds ui_host (BLT2_BUILD_UI_HOST) on the test channel; OFF otherwise = release packaging:
#           the live channel, tools/macos/build_app.sh (ui_host off), the Android, Switch and PS4 builds (no ui_host).
#     ON / OFF: forced.
#   Hooks OFF and ui_host requested: ui_host is not built (its checks need the hooks), with a status line saying so.
#
# Included (at the top level of the CMake directory that defines blt2_ui) by cmake/blt2_build_stamp.cmake, so the one existing include in
# app20/CMakeLists.txt (an identity input, which this change leaves alone) is enough; blt2_build_stamp_setup() then calls
# blt2_ui_hooks_setup(). NOT an identity input (ui/ and cmake/blt2_build_stamp.cmake are outside both identity lists).

set(BLT2_UI_TEST_HOOKS "AUTO" CACHE STRING "ui/ test-hook strings for tests/ui_host: AUTO | ON | OFF (AUTO = on where ui_host is built on the test channel)")
set_property(CACHE BLT2_UI_TEST_HOOKS PROPERTY STRINGS AUTO ON OFF)
if(NOT BLT2_UI_TEST_HOOKS MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "BLT2_UI_TEST_HOOKS must be AUTO, ON or OFF (got '${BLT2_UI_TEST_HOOKS}')")
endif()
if(BLT2_UI_TEST_HOOKS STREQUAL "AUTO")
  if(BLT2_BUILD_UI_HOST AND NOT BLT2_CHANNEL STREQUAL "live")
    set(_BLT2_UI_HOOKS ON)
  else()
    set(_BLT2_UI_HOOKS OFF)
  endif()
else()
  set(_BLT2_UI_HOOKS ${BLT2_UI_TEST_HOOKS})
endif()
if(BLT2_BUILD_UI_HOST AND NOT _BLT2_UI_HOOKS)
  message(STATUS "app20: ui test hooks OFF -> ui_host is not built (a normal variable shadows the BLT2_BUILD_UI_HOST option)")
  set(BLT2_BUILD_UI_HOST OFF)
endif()

function(blt2_ui_hooks_setup target)
  if(_BLT2_UI_HOOKS)
    target_compile_definitions(${target} PUBLIC BLT2_UI_TEST_HOOKS=1)
  endif()
  message(STATUS "app20: ui test hooks ${_BLT2_UI_HOOKS} for ${target}")
endfunction()
