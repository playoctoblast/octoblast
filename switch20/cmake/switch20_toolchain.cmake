# switch20_toolchain.cmake -- E10 (blt2-2.0/docs/E10_SWITCH_SPIKE.md): the
# devkitPro Nintendo Switch toolchain (devkitA64 + libnx + portlibs) for the
# 2.0 Switch runner. A thin wrapper so the E10 build has its own toolchain
# entry point and never touches the desktop (wp2) configuration:
#
#   cmake -S switch20 -B switch20/build-interp \
#         -DCMAKE_TOOLCHAIN_FILE=switch20/cmake/switch20_toolchain.cmake \
#         -DCMAKE_BUILD_TYPE=Release -DENABLE_JIT=OFF
#
# switch20/tools/build_switch.sh runs both variants (interp, jit).
if(NOT DEFINED ENV{DEVKITPRO} OR "$ENV{DEVKITPRO}" STREQUAL "")
  set(ENV{DEVKITPRO} /opt/devkitpro)
endif()
set(DEVKITPRO $ENV{DEVKITPRO})
include(${DEVKITPRO}/cmake/Switch.cmake)
