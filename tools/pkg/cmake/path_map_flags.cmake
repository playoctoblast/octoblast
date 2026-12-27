# path_map_flags.cmake -- [SEC-7, SEC1-18] packaging builds only: -DCMAKE_PROJECT_INCLUDE=<this file> -DBLT2_PATH_MAP_FLAGS="-ffile-prefix-map=A=B;..."
#
# ADDS the path-map flags to the compile options. It must not be done with -DCMAKE_C_FLAGS / -DCMAKE_CXX_FLAGS: devkitPro sets its platform
# flags (-march, -mtp=soft, -ftls-model, -D__SWITCH__, section flags) only through CMAKE_<LANG>_FLAGS_INIT, which CMake ignores once
# CMAKE_<LANG>_FLAGS is given on the command line. add_compile_options leaves every other flag as it is.
if(BLT2_PATH_MAP_FLAGS)
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:${BLT2_PATH_MAP_FLAGS}>")
endif()
