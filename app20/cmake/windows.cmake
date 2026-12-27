# app20/cmake/windows.cmake -- Windows x64 (MSYS2 MINGW64 / mingw-w64) toolchain and
# runtime helpers for app20 (docs/U3_PLAN.md §2.1, §5 track D; W1_REPORT.md).
#
# Can be used both as:
#   1) -DCMAKE_TOOLCHAIN_FILE=app20/cmake/windows.cmake when configuring app20/CMakeLists.txt
#      (or cross-compiling from Linux/macOS with x86_64-w64-mingw32-g++), and
#   2) include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/windows.cmake) from a top-level
#      app20/CMakeLists.txt hook.
#
# Enforces W1/U3 Windows rules:
#   * static libstdc++, libgcc, and winpthread (-static) so no MinGW runtime DLL is needed;
#   * SDL2 stays dynamic (SDL2.dll from MSYS2 MINGW64 copied next to the executables);
#   * links ws2_32 (Winsock2, SIO_UDP_CONNRESET), winmm, and bcrypt for blt2_app / session;
#   * pins BLT2_BASH / BLT2_BASH_TEST to MSYS2 bash.exe so CTest never picks WSL bash.exe.

if(NOT CMAKE_HOST_WIN32)
  set(CMAKE_SYSTEM_NAME Windows)
  set(CMAKE_SYSTEM_PROCESSOR x86_64)

  if(NOT CMAKE_C_COMPILER)
    find_program(_blt2_mingw_cc NAMES x86_64-w64-mingw32-gcc-posix x86_64-w64-mingw32-gcc)
    if(_blt2_mingw_cc)
      set(CMAKE_C_COMPILER "${_blt2_mingw_cc}")
    endif()
  endif()
  if(NOT CMAKE_CXX_COMPILER)
    find_program(_blt2_mingw_cxx NAMES x86_64-w64-mingw32-g++-posix x86_64-w64-mingw32-g++)
    if(_blt2_mingw_cxx)
      set(CMAKE_CXX_COMPILER "${_blt2_mingw_cxx}")
    endif()
  endif()
  if(NOT CMAKE_RC_COMPILER)
    find_program(_blt2_mingw_rc NAMES x86_64-w64-mingw32-windres)
    if(_blt2_mingw_rc)
      set(CMAKE_RC_COMPILER "${_blt2_mingw_rc}")
    endif()
  endif()
else()
  # Native MSYS2 MINGW64 environment inside the Windows 11 VM
  if(EXISTS "C:/msys64/mingw64")
    list(PREPEND CMAKE_PREFIX_PATH "C:/msys64/mingw64")
  endif()
  if(NOT CMAKE_C_COMPILER AND EXISTS "C:/msys64/mingw64/bin/gcc.exe")
    set(CMAKE_C_COMPILER "C:/msys64/mingw64/bin/gcc.exe")
  endif()
  if(NOT CMAKE_CXX_COMPILER AND EXISTS "C:/msys64/mingw64/bin/g++.exe")
    set(CMAKE_CXX_COMPILER "C:/msys64/mingw64/bin/g++.exe")
  endif()
  if(EXISTS "C:/msys64/usr/bin/bash.exe")
    set(BLT2_BASH "C:/msys64/usr/bin/bash.exe" CACHE FILEPATH "MSYS2 bash for check_layers.sh" FORCE)
    set(BLT2_BASH_TEST "C:/msys64/usr/bin/bash.exe" CACHE FILEPATH "MSYS2 bash for CTest" FORCE)
  endif()
endif()

# REL-2: the melonDS core (and the code that includes <cmath>/<math.h>) wants M_PI & co. under MinGW; they exist only with
# _USE_MATH_DEFINES. Part of the toolchain's initial flags, so a plain configure no longer needs -DCMAKE_C(XX)_FLAGS (the VM
# scripts still pass them: the command line wins over the initial value, so nothing changes there). Compile flags are no
# identity input. (CMake reads a toolchain file twice per configure: append once.)
foreach(_blt2_lang C CXX)
  if(NOT "${CMAKE_${_blt2_lang}_FLAGS_INIT}" MATCHES "_USE_MATH_DEFINES")
    string(APPEND CMAKE_${_blt2_lang}_FLAGS_INIT " -D_USE_MATH_DEFINES")
  endif()
endforeach()

# Static libstdc++ / libgcc / winpthread (W1_REPORT.md §1, §3).
# Note: MSYS2's SDL2::SDL2 imported target links libSDL2.dll.a by full path, so SDL2.dll
# remains the only non-system DLL import while all MinGW runtime libraries link statically.
set(BLT2_WIN_STATIC_LDFLAGS "-static -static-libgcc -static-libstdc++")
set(CMAKE_EXE_LINKER_FLAGS_INIT "${BLT2_WIN_STATIC_LDFLAGS}")
if(NOT DEFINED CACHE{CMAKE_EXE_LINKER_FLAGS} OR NOT "${CMAKE_EXE_LINKER_FLAGS}" MATCHES "-static")
  set(CMAKE_EXE_LINKER_FLAGS "${BLT2_WIN_STATIC_LDFLAGS}" CACHE STRING "Linker flags for executables" FORCE)
endif()

# Ensure Winsock2 (ws2_32) and Windows multimedia/crypto libraries are appended after all
# static archives (blt2_app uses Winsock2 in app/net_sock.cpp).
set(BLT2_WIN_STD_LIBS
    "-lws2_32 -lwinmm -lbcrypt -limm32 -lversion -lsetupapi -lkernel32 -luser32 -lgdi32 -lwinspool -lshell32 -lole32 -loleaut32 -luuid -lcomdlg32 -ladvapi32")
set(CMAKE_C_STANDARD_LIBRARIES_INIT "${BLT2_WIN_STD_LIBS}")
set(CMAKE_CXX_STANDARD_LIBRARIES_INIT "${BLT2_WIN_STD_LIBS}")
set(CMAKE_C_STANDARD_LIBRARIES "${BLT2_WIN_STD_LIBS}" CACHE STRING "Libraries linked by default with all C applications." FORCE)
set(CMAKE_CXX_STANDARD_LIBRARIES "${BLT2_WIN_STD_LIBS}" CACHE STRING "Libraries linked by default with all C++ applications." FORCE)

# Helper to copy SDL2.dll from MSYS2 MINGW64 next to built executables.
function(blt2_stage_windows_sdl2_dll DEST_DIR)
  set(_sdl2_candidates
      "C:/msys64/mingw64/bin/SDL2.dll"
      "/mingw64/bin/SDL2.dll")
  if(DEFINED ENV{MINGW_PREFIX} AND NOT "$ENV{MINGW_PREFIX}" STREQUAL "")
    list(PREPEND _sdl2_candidates "$ENV{MINGW_PREFIX}/bin/SDL2.dll")
  endif()
  foreach(_cand IN LISTS _sdl2_candidates)
    if(EXISTS "${_cand}")
      file(MAKE_DIRECTORY "${DEST_DIR}")
      file(COPY_FILE "${_cand}" "${DEST_DIR}/SDL2.dll" ONLY_IF_DIFFERENT)
      set(BLT2_WINDOWS_SDL2_DLL "${_cand}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
endfunction()

get_property(_blt2_in_try_compile GLOBAL PROPERTY IN_TRY_COMPILE)
if(NOT _blt2_in_try_compile AND DEFINED CMAKE_BINARY_DIR AND NOT "${CMAKE_BINARY_DIR}" STREQUAL "")
  blt2_stage_windows_sdl2_dll("${CMAKE_BINARY_DIR}")
endif()

# Application manifest of blt2.exe (2.0.1 hotfix): activeCodePage=UTF-8, so the narrow file APIs (fopen, std::ifstream(std::string),
# CreateFileA) read the UTF-8 paths the app keeps in std::string; without it a Turkish "Masaüstü" folder breaks every file access.
# Wired only from here: CMake includes cmake/windows/attach_manifest.cmake after the top-level project() call, which defers
# the target_sources() of the compiled blt2.rc to the end of the top-level directory (the target `blt2` does not exist yet while
# a toolchain file runs). Nothing under host/, session/, app/ or the hashed CMake files is touched: the network identity is unchanged.
get_property(_blt2_in_try_compile GLOBAL PROPERTY IN_TRY_COMPILE)
if(NOT _blt2_in_try_compile AND NOT CMAKE_VERSION VERSION_LESS 3.19)
  # (CMake reads a toolchain file twice per configure, so "already set" may be our own value)
  set(_blt2_attach "${CMAKE_CURRENT_LIST_DIR}/windows/attach_manifest.cmake")
  if(NOT CMAKE_PROJECT_INCLUDE OR CMAKE_PROJECT_INCLUDE STREQUAL _blt2_attach)
    set(CMAKE_PROJECT_INCLUDE "${_blt2_attach}")
  else()
    message(WARNING "windows.cmake: CMAKE_PROJECT_INCLUDE is already set (${CMAKE_PROJECT_INCLUDE}); blt2.exe gets NO UTF-8 manifest")
  endif()
endif()

# When included from app20/CMakeLists.txt after targets are defined:
if(TARGET blt2_app)
  target_link_libraries(blt2_app PUBLIC ws2_32)
endif()
if(TARGET ui_host AND EXISTS "C:/msys64/mingw64/bin/SDL2.dll")
  add_custom_command(TARGET ui_host POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "C:/msys64/mingw64/bin/SDL2.dll" "$<TARGET_FILE_DIR:ui_host>/SDL2.dll"
    COMMENT "app20: staging SDL2.dll next to ui_host.exe"
    VERBATIM)
endif()
