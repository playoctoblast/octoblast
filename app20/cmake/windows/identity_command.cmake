# app20/cmake/windows/identity_command.cmake -- [3.7 DOGRULA-WIN] cmd.exe takes a command line of at most 8191 characters, also inside a .bat file.
# cmake/blt2_app.cmake gives the network identity's script the list of its input files as one argument (-DFILES=a|b|...); with 258 files that
# line is about 8400 characters, and the Windows build stopped with "'wp2' is not recognized as an internal or external command".
#
# Here the target blt2_app_static_identity gets the same script with the same values from a small file in the build folder instead of from the
# command line. Windows only, and outside every identity input (host/, session/, app/, CMakeLists.txt, blt2_app.cmake, the script itself): the
# identity a Windows build prints stays the one of the same sources on a Mac. When blt2_app.cmake itself passes the list in a file (that moves the
# room static of every platform), this file can go.
# (CMake keeps a command that a function of the same name replaces as _<name>; every other target is passed on argument by argument.)
function(add_custom_target _name)
  set(_args "")
  set(_defs "")
  set(_script "")
  set(_n 1)
  while(_n LESS ARGC)
    set(_a "${ARGV${_n}}")
    if(_name STREQUAL "blt2_app_static_identity" AND _a MATCHES "^-D([A-Z_]+)=(.*)$")
      string(APPEND _defs "set(${CMAKE_MATCH_1} [==[${CMAKE_MATCH_2}]==])\n")
    elseif(_name STREQUAL "blt2_app_static_identity" AND _a STREQUAL "-P")
      math(EXPR _n "${_n} + 1")
      set(_script "${CMAKE_BINARY_DIR}/identity/run_static_identity.cmake")
      file(WRITE "${_script}" "# made by app20/cmake/windows/identity_command.cmake\n${_defs}include([==[${ARGV${_n}}]==])\n")
      string(APPEND _args " [==[-P]==] [==[${_script}]==]")
    else()
      string(APPEND _args " [==[${_a}]==]")
    endif()
    math(EXPR _n "${_n} + 1")
  endwhile()
  if(_name STREQUAL "blt2_app_static_identity" AND NOT _script)
    message(FATAL_ERROR "identity_command.cmake: the call of blt2_app_static_identity in cmake/blt2_app.cmake has another shape now")
  endif()
  cmake_language(EVAL CODE "_add_custom_target([==[${_name}]==]${_args})")
endfunction()
