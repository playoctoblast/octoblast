# app20/cmake/windows/attach_manifest.cmake -- included by CMake after the top-level project() call
# (cmake/windows.cmake sets CMAKE_PROJECT_INCLUDE to this file). It defers one function to the end of the top-level
# directory, when the target `blt2` exists, and adds the compiled application manifest (blt2.rc -> blt2.manifest:
# activeCodePage UTF-8) to it as an external object. Lives outside host/, session/, app/ and the hashed CMake files,
# so the network identity of the build does not change.
if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
  return()   # only the top-level project(); the sub-projects (melonDS core, ...) get nothing
endif()
if(NOT WIN32)
  return()
endif()

include("${CMAKE_CURRENT_LIST_DIR}/identity_command.cmake")   # [3.7 DOGRULA-WIN] the identity's command line is too long for cmd.exe

function(blt2_windows_attach_manifest)
  get_property(res_dir GLOBAL PROPERTY BLT2_WINDOWS_RES_DIR)   # (the arguments of a deferred call are evaluated late)
  if(NOT TARGET blt2)
    return()   # e.g. the tests-only configuration (-DBLT2_BUILD_HOST=OFF)
  endif()
  get_target_property(_type blt2 TYPE)
  if(NOT _type STREQUAL "EXECUTABLE")
    return()
  endif()
  find_program(BLT2_WINDRES NAMES windres x86_64-w64-mingw32-windres)
  if(NOT BLT2_WINDRES)
    message(FATAL_ERROR "blt2.exe needs its application manifest (UTF-8 active code page), but windres was not found")
  endif()
  set(_obj "${CMAKE_CURRENT_BINARY_DIR}/blt2_manifest_rc.o")
  # [v3 polish 1] the public v3 channel adds its version resource (the name "Octoblast"; blt2.rc)
  # [v3 r-host] ... and the 3.0 icon (assets/icon/octoblast.ico, icon group 1; blt2.rc)
  set(_defs "")
  if(BLT2_V3_SETUP)
    list(APPEND _defs "--define=BLT2_V3_SETUP=1")
    if(BLT2_CHANNEL STREQUAL "live")
      list(APPEND _defs "--define=BLT2_CHANNEL_LIVE=1")
    endif()
  endif()
  add_custom_command(
    OUTPUT "${_obj}"
    COMMAND "${BLT2_WINDRES}" ${_defs} --input=blt2.rc --output=${_obj} --output-format=coff --include-dir=${res_dir}
    WORKING_DIRECTORY "${res_dir}"
    DEPENDS "${res_dir}/blt2.rc" "${res_dir}/blt2.manifest" "${res_dir}/../../assets/icon/octoblast.ico"
    COMMENT "blt2: compiling the application manifest (UTF-8 active code page)"
    VERBATIM)
  set_source_files_properties("${_obj}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
  target_sources(blt2 PRIVATE "${_obj}")
endfunction()

set_property(GLOBAL PROPERTY BLT2_WINDOWS_RES_DIR "${CMAKE_CURRENT_LIST_DIR}")
cmake_language(DEFER CALL blt2_windows_attach_manifest)
