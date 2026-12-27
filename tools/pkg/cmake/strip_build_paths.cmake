# strip_build_paths.cmake -- [SEC-7, SEC1-18] packaging builds only: -DCMAKE_PROJECT_blt2_app20_INCLUDE=<this file>.
#
# app20/CMakeLists.txt and cmake/blt2_app.cmake give the desktop app a compile definition BLT2_DEFAULT_ASSETS_DIR="<source tree>/assets",
# a developer convenience (main_desktop.cpp falls back to it when it finds no assets next to the executable). In a package that string
# is the build machine's user name and folder layout. Those two files are inputs of the network identity (option R), so they are not
# edited for this; instead this hook removes the definition from the targets at the end of app20's configure. main_desktop.cpp then
# uses its own default "" (#ifndef BLT2_DEFAULT_ASSETS_DIR). The hook is a no-op once the definition is gone from the sources.
# No source file, no hashed file and no code the emulation runs is touched: the network identity is unchanged (checked, docs/v35/SEC-7.md).
function(blt2_strip_default_assets_dir)
  foreach(t blt2 host_tests)
    if(TARGET ${t})
      get_target_property(defs ${t} COMPILE_DEFINITIONS)
      if(defs)
        list(FILTER defs EXCLUDE REGEX "^BLT2_DEFAULT_ASSETS_DIR=")
        set_property(TARGET ${t} PROPERTY COMPILE_DEFINITIONS "${defs}")
      endif()
    endif()
  endforeach()
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL blt2_strip_default_assets_dir)
