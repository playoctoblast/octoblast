# ps4/cmake/ps4_toolchain.cmake -- CMake toolchain file for the PS4 port (PS4-1, docs/v31/w1_PS4-1.md).
#
# Thin wrapper over PacBrew's ps4.cmake (https://github.com/PacBrew/ps4-openorbis, vars/ps4.cmake), which targets the
# OpenOrbis PS4 Toolchain (v0.5.4) with a clang + ld.lld from the host. It expects an SDK root with bin/{clang,clang++,
# ld.lld,llvm-ar,...}, include/, lib/, link.x and cmake/ps4.cmake: ps4/tools/setup_sdk.sh builds that root as a set of
# symlinks over the extracted toolchain and Homebrew LLVM/lld, so nothing in the downloaded folders is modified.
#
#   export PS4_SDK=<toolchains>/ps4-sdk
#   cmake -S ps4 -B <build> -DCMAKE_TOOLCHAIN_FILE=ps4/cmake/ps4_toolchain.cmake -DPS4_SDL_PREFIX=<sdl-prefix>
#
# It defines __ORBIS__, __PS4__, __OPENORBIS__ and PS4 for every compile (clang itself predefines only __FreeBSD__=12).
# This file is outside every identity input (ps4/ is a top-level folder like switch20/).
if(NOT DEFINED ENV{PS4_SDK} OR "$ENV{PS4_SDK}" STREQUAL "")
  message(FATAL_ERROR "set PS4_SDK to the SDK root made by ps4/tools/setup_sdk.sh")
endif()
set(ENV{OPENORBIS} "$ENV{PS4_SDK}")
set(ENV{OO_PS4_TOOLCHAIN} "$ENV{PS4_SDK}")
include($ENV{PS4_SDK}/cmake/ps4.cmake)
# the link rule of ps4.cmake needs crt1.o and link.x, which a compiler check does not provide
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
