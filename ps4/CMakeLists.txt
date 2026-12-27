# ps4/CMakeLists.txt -- PS4 port, step PS4-1 (docs/v31/w1_PS4-1.md; plan: bomberman-lt2/docs/release/V31_PS4_PLAN.md).
#
# Two things build here, both only with the PS4 toolchain file (ps4/cmake/ps4_toolchain.cmake):
#   * the probes: probe_hello (C++ runtime) and probe_sdl (PacBrew SDL 2.0.18: window, pad, tone), linked to ELF files
#     that ps4/tools/make_pkg.sh turns into TEST packages;
#   * the compile audit (PS4_BUILD_AUDIT): the shared sources app20/session, app20/app (+ replay), app20/ui, ImGui and
#     wp2/net_src compiled UNCHANGED against the PS4 sysroot, objects only, to list what the toolchain lacks.
#   * PS4-2i (docs/v31/w1_PS42I.md): probe_sys (console probe without any executable-memory item) and, with
#     PS4_BUILD_BENCH, ps4bench (the interpreter speed run + rec8 replay, cmake/ps4_bench.cmake).
# Without the PS4 toolchain file (host build, desk checks) only ps4bench and probe_sys are built, for this machine.
# Nothing here is part of the desktop build or of any identity input.
cmake_minimum_required(VERSION 3.16)
project(blt2_ps4 C CXX ASM)

set(PS4_SDL_PREFIX "" CACHE PATH "install prefix of the PS4 SDL 2.0.18 (ps4/tools/build_sdl.sh)")
option(PS4_BUILD_PROBES "probe_hello and probe_sdl" ON)
option(PS4_BUILD_AUDIT "compile-only audit of the shared code" ON)
option(PS4_BUILD_CORE_AUDIT "compile-only audit of the melonDS core (x64 JIT on)" OFF)
option(PS4_BUILD_BENCH "ps4bench: interpreter speed run + rec8 replay (needs switch20/melonDS-sw and the layer A/C files)" OFF)
option(PS4_BUILD_APP "blt2_app20_ps4: the REAL app (app20/*) for the PS4, TEST or live channel (cmake/ps4_app.cmake, PS4-6)" OFF)
set(PS4_CORE_SRC "" CACHE PATH "melonDS-2.0/src of the checkout (audit only)")
set(PS4_IDENTITY_DIR "" CACHE PATH "directory holding blt2_static_identity.h (audit only; made by the desktop build's identity target)")

get_filename_component(PS4_REPO "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# clang predefines the macro `unix` (= 1) in its GNU dialects on this target, as GCC does on Linux; the shared code
# names parameters `unix` (app20/app/replay/replay_store.h:121). -Uunix keeps every shared file unchanged.
add_compile_options(-Uunix)

if(NOT PS4)
  # host build (desk checks): the bench and the probe's portable steps, no PS4 library
  find_package(Threads REQUIRED)
  add_executable(probe_sys probes/sys/main.cpp)
  target_link_libraries(probe_sys PRIVATE Threads::Threads)
  if(PS4_BUILD_BENCH)
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ps4_bench.cmake)
  endif()
  if(PS4_BUILD_APP)   # PS4-8: the host desk check of the real PS4 main program (ps4/tools/host_auto.sh), never a product
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ps4_app.cmake)
  endif()
  return()
endif()

# SDL 2.0.18 (PacBrew fork) + the system libraries its PS4 drivers need (sdl2.pc of the build)
function(ps4_link_sdl tgt)
  target_include_directories(${tgt} PRIVATE ${PS4_SDL_PREFIX}/include/SDL2)
  target_compile_definitions(${tgt} PRIVATE _REENTRANT)
  target_link_libraries(${tgt} PRIVATE ${PS4_SDL_PREFIX}/lib/libSDL2.a
      pthread m SceSystemService SceSysUtil SceSysmodule SceUserService SceAudioOut ScePad ScePigletv2VSH SceVideoOut)
endfunction()

# ps4/ own pieces that cover toolchain gaps of the shared code (docs/v31/w1_PS4-1.md section 4); linked into the real
# executable later. Needs -lSceNet too (resolver DNS lookup of libc.a: sceNetGetDnsInfo).
# PS4-1c: src/clock_shim.c translates the Linux clock ids of the toolchain's <time.h> to the FreeBSD ones of libkernel
# (steady_clock read user CPU time and did not advance while sleeping); needs the link options --wrap=clock_gettime
# --wrap=clock_getres (ps4_use_clock_shim()).
add_library(ps4_shims STATIC src/cxa_thread_atexit.cpp src/clock_shim.c)
# PS4-1c: PT_TLS alignment 32 (src/tls_align.c, ps4/tools/check_elf.py): every PS4 executable must carry it.
function(ps4_use_tls_align tgt)
  target_sources(${tgt} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/tls_align.c)
endfunction()
function(ps4_use_clock_shim tgt)
  target_link_libraries(${tgt} PRIVATE ps4_shims)
  target_link_options(${tgt} PRIVATE --wrap=clock_gettime --wrap=clock_getres)
endfunction()

if(PS4_BUILD_PROBES)
  add_executable(probe_hello probes/hello/main.cpp)
  set_target_properties(probe_hello PROPERTIES SUFFIX ".elf")
  # Exceptions (PS4-1b): the default line puts -lSceLibcInternal before -lc++, so the unwinder (_Unwind_RaiseException,
  # _Unwind_Resume, _Unwind_DeleteException) resolved to the stub .so and became a console import that 9.00 does not
  # resolve (CE-34878-0, PRX_NOT_RESOLVED_FUNCTION). Listing c++ first takes the unwinder from libc++.a (static).
  target_link_libraries(probe_hello PRIVATE c++ SceSystemService)
  ps4_use_clock_shim(probe_hello)
  ps4_use_tls_align(probe_hello)
  # PS4-2i part A: the system probe (CPU, clocks, sleeps, runtime, files, WC memory, network, entropy); no SDL
  add_executable(probe_sys probes/sys/main.cpp)
  set_target_properties(probe_sys PROPERTIES SUFFIX ".elf")
  target_link_libraries(probe_sys PRIVATE c++ SceSystemService SceNet SceNetCtl)
  ps4_use_clock_shim(probe_sys)
  ps4_use_tls_align(probe_sys)
  if(PS4_SDL_PREFIX)
    add_executable(probe_sdl probes/sdl/main.c)
    set_target_properties(probe_sdl PROPERTIES SUFFIX ".elf")
    ps4_link_sdl(probe_sdl)
    ps4_use_tls_align(probe_sdl)
  endif()
endif()

if(PS4_BUILD_AUDIT)
  include(${CMAKE_CURRENT_SOURCE_DIR}/audit/audit.cmake)
endif()
if(PS4_BUILD_CORE_AUDIT)
  include(${CMAKE_CURRENT_SOURCE_DIR}/audit/core.cmake)
endif()
if(PS4_BUILD_BENCH)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ps4_bench.cmake)
endif()
# PS4-6 (docs/v35/PS4-6.md): the real app. Last, so its add_compile_options (-march, path maps) touch no earlier target.
if(PS4_BUILD_APP)
  include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/ps4_app.cmake)
endif()
