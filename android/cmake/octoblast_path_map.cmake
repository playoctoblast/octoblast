# android/cmake/octoblast_path_map.cmake -- [AND-14-HAZIRLIK] release builds only: -DCMAKE_PROJECT_INCLUDE=<this file> -DBLT2_PATH_MAP_FLAGS="-ffile-prefix-map=A=B;..."
#
# Like tools/pkg/cmake/path_map_flags.cmake (SEC-7: no build machine path in the binaries) but ALSO for assembler sources: melonDS's
# ARMJIT_Linkage.S stores its compile directory in the debug info, and with it the GNU build-id of libmain.so would differ between two
# builds in different folders (found by the reproducibility check of docs/v35/AND-14-HAZIRLIK.md). add_compile_options leaves every
# other flag of the NDK toolchain as it is.
if(BLT2_PATH_MAP_FLAGS)
  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX,ASM>:${BLT2_PATH_MAP_FLAGS}>")
endif()
