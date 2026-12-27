# app20/cmake/blt2_build_stamp.cmake -- [3.5 SURUM-YAZI] the build number shown beside the version on the main screen.
#
#   include(cmake/blt2_build_stamp.cmake)
#   blt2_build_stamp_setup(blt2_ui)        # once per build system (desktop/Android/iOS, Switch, PS4), on the target that holds ui/
#
# What it does: finds the build number at CONFIGURE time and writes <build>/blt2_build_stamp/blt2_build_stamp.h
#   #define BLT2_BUILD_NUMBER "1234"       the number of commits behind HEAD (git rev-list --count HEAD): grows with every commit
#   #define BLT2_BUILD_HASH   "abc1234"    the short commit hash (the exact build; ui/build_stamp.h exposes it, the main screen shows only the number)
# and puts that directory on the include path of the target. Only ui/build_stamp.cpp includes the header (guarded by __has_include),
# so a change of the number recompiles that one file.
#
# Where the number comes from, in this order (the same commit gives the same number on every platform: it is a property of the
# commit, not of the machine or the time):
#   1. -DBLT2_BUILD_STAMP="1234 abc1234"      (or just "1234") a packaging script that knows better
#   2. git, when this tree is the top level of its own repository (an unrelated outer repository is ignored): the number of commits,
#      unless that repository TRACKS app20/BUILD_STAMP: then the number written there. [3.7 Y-WINDOWS, U-SURUM-1] The public source
#      repository has a short history of its own; its export (tools/repo/public/public_tree.py) commits the number of the source it was
#      made from, so an app built there does not call itself older than the release. The hash stays that repository's own commit.
#   3. the file app20/BUILD_STAMP, one line "1234 abc1234" (untracked: tools/repo/build_stamp.sh writes it into a tree that is
#      copied without .git: the Windows VM stage, a source tarball)
#   4. nothing: the header defines empty strings and the main screen shows the version alone.
# A configure re-runs when the checked-out commit changes (HEAD and its branch file are configure dependencies), so a rebuild after a
# new commit carries the new number.
#
# NOT an identity input: the generated header lives in the build directory, ui/ is outside both identity lists (room static: host/
# session/ app/; simulation static: the files named in cmake/blt2_sim_identity.cmake), and this file is listed in neither. The two
# statics are printed before and after in docs/v35/SURUM-YAZI.md.

set(_BLT2_STAMP_APP20_DIR "${CMAKE_CURRENT_LIST_DIR}/..")

# [KUCUK-TEMIZLIK 2] the same include point also decides the UI test hooks (cmake/blt2_ui_hooks.cmake; top-level code, then blt2_ui_hooks_setup())
include(${CMAKE_CURRENT_LIST_DIR}/blt2_ui_hooks.cmake)

# [3.7 V-LISANS] ... and the licence check: every linked library has an entry in tools/licences/components.json, or the configure stops
include(${CMAKE_CURRENT_LIST_DIR}/blt2_licence_check.cmake)

function(blt2_build_stamp_setup target)
  get_filename_component(_app20 "${_BLT2_STAMP_APP20_DIR}" ABSOLUTE)
  set(_num "")
  set(_hash "")
  set(_how "none")

  if(BLT2_BUILD_STAMP)
    string(REGEX MATCH "^[0-9]+" _num "${BLT2_BUILD_STAMP}")
    string(REGEX MATCH "[0-9a-fA-F]+$" _hash_try "${BLT2_BUILD_STAMP}")
    if(NOT BLT2_BUILD_STAMP MATCHES "^[0-9]+$" AND _hash_try)
      set(_hash "${_hash_try}")
    endif()
    set(_how "-DBLT2_BUILD_STAMP")
  endif()

  if(_num STREQUAL "")
    find_package(Git QUIET)
    if(GIT_FOUND)
      execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" rev-parse --show-toplevel
                      OUTPUT_VARIABLE _top OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc)
      get_filename_component(_want "${_app20}/.." REALPATH)
      if(_rc EQUAL 0 AND _top)
        get_filename_component(_top "${_top}" REALPATH)
      endif()
      if(_rc EQUAL 0 AND "${_top}" STREQUAL "${_want}")
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" rev-list --count HEAD
                        OUTPUT_VARIABLE _n OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc2)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" rev-parse --short=7 HEAD
                        OUTPUT_VARIABLE _h OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE _rc3)
        if(_rc2 EQUAL 0 AND _n MATCHES "^[0-9]+$")
          set(_num "${_n}")
          set(_how "git")
          execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" ls-files --error-unmatch BUILD_STAMP
                          OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE _rc4)
          if(_rc4 EQUAL 0 AND EXISTS "${_app20}/BUILD_STAMP")   # tracked: the written number wins over a short history
            file(STRINGS "${_app20}/BUILD_STAMP" _line LIMIT_COUNT 1)
            if(_line MATCHES "^([0-9]+)( [0-9a-fA-F]+)?$")
              set(_num "${CMAKE_MATCH_1}")
              set(_how "tracked app20/BUILD_STAMP")
            endif()
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_app20}/BUILD_STAMP")
          endif()
          if(_rc3 EQUAL 0 AND _h MATCHES "^[0-9a-f]+$")
            set(_hash "${_h}")
          endif()
          # re-configure when the commit changes: HEAD (a branch switch), the branch file (a commit), packed-refs
          set(_deps "")
          execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" symbolic-ref -q HEAD
                          OUTPUT_VARIABLE _ref OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
          foreach(_what HEAD "${_ref}" packed-refs)
            if(NOT _what STREQUAL "")
              execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_app20}" rev-parse --git-path "${_what}"
                              OUTPUT_VARIABLE _gp OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
              if(_gp)
                get_filename_component(_gp "${_gp}" ABSOLUTE BASE_DIR "${_app20}")
                if(EXISTS "${_gp}")
                  list(APPEND _deps "${_gp}")
                endif()
              endif()
            endif()
          endforeach()
          if(_deps)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_deps})
          endif()
        endif()
      endif()
    endif()
  endif()

  if(_num STREQUAL "" AND EXISTS "${_app20}/BUILD_STAMP")
    file(STRINGS "${_app20}/BUILD_STAMP" _line LIMIT_COUNT 1)
    if(_line MATCHES "^([0-9]+)( ([0-9a-fA-F]+))?$")
      set(_num "${CMAKE_MATCH_1}")
      set(_hash "${CMAKE_MATCH_3}")
      set(_how "app20/BUILD_STAMP")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_app20}/BUILD_STAMP")
    endif()
  endif()

  set(_dir "${CMAKE_CURRENT_BINARY_DIR}/blt2_build_stamp")
  set(_text "// generated by app20/cmake/blt2_build_stamp.cmake: never edited, never tracked, never an identity input\n#pragma once\n#define BLT2_BUILD_NUMBER \"${_num}\"\n#define BLT2_BUILD_HASH \"${_hash}\"\n")
  set(_old "")
  if(EXISTS "${_dir}/blt2_build_stamp.h")
    file(READ "${_dir}/blt2_build_stamp.h" _old)
  endif()
  if(NOT _old STREQUAL _text)   # an unchanged number leaves the file (and every object that includes it) alone
    file(MAKE_DIRECTORY "${_dir}")
    file(WRITE "${_dir}/blt2_build_stamp.h" "${_text}")
  endif()
  target_include_directories(${target} PRIVATE "${_dir}")
  blt2_ui_hooks_setup(${target})
  message(STATUS "app20: build stamp '${_num}' '${_hash}' (${_how}) for ${target}")
endfunction()
