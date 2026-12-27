# cmake -DROOT=<blt2-2.0> -P check_sim_scope.cmake   (ctest sim_identity_scope; [REPLAY-SIMID], docs/v35/REPLAY-SIMID.md)
#
# The simulation identity's file list (cmake/blt2_sim_identity.cmake) must not rot silently:
#   1. every file directly in a watched directory (app20/session, app20/spect) is classified IN or OUT, every subdirectory
#      of it is an OUT directory; an unclassified new file FAILS (decide, with a reason, whether it can change the game);
#   2. every IN and OUT entry exists (a stale entry fails);
#   3. the whole-directory IN rules hash every file of their directory (a file type the pattern misses fails);
#   4. every directory and file directly in app20/ is a watched directory, a pinned OUT directory or a pinned OUT file;
#   5. the OUT directory list and the watched directory list equal the literals pinned below (changing either needs this
#      file changed too: the review sees it).
if(NOT DEFINED ROOT)
  message(FATAL_ERROR "check_sim_scope: -DROOT=<blt2-2.0> missing")
endif()
include(${CMAKE_CURRENT_LIST_DIR}/blt2_sim_identity.cmake)

set(_pinned_out_dirs
    app20/app app20/assets app20/cmake app20/host app20/lansrv app20/present app20/sfx app20/third_party app20/tests
    app20/tools app20/ui app20/voice app20/session/switch app20/spect/tests)
set(_pinned_watched app20/session app20/spect)
set(_fail "")

# 5. the pins
if(NOT "${BLT2_SIM_OUT_DIRS}" STREQUAL "${_pinned_out_dirs}")
  string(APPEND _fail "\n  the OUT directory list changed: [${BLT2_SIM_OUT_DIRS}] (pinned: [${_pinned_out_dirs}])")
endif()
if(NOT "${BLT2_SIM_WATCHED_DIRS}" STREQUAL "${_pinned_watched}")
  string(APPEND _fail "\n  the watched directory list changed: [${BLT2_SIM_WATCHED_DIRS}] (pinned: [${_pinned_watched}])")
endif()

# 2. every entry exists
foreach(f IN LISTS BLT2_SIM_IN_FILES BLT2_SIM_OUT_FILES BLT2_SIM_OUT_TOP_FILES)
  if(NOT EXISTS "${ROOT}/${f}" OR IS_DIRECTORY "${ROOT}/${f}")
    string(APPEND _fail "\n  listed file missing: ${f}")
  endif()
endforeach()
foreach(d IN LISTS BLT2_SIM_OUT_DIRS BLT2_SIM_WATCHED_DIRS)
  if(NOT IS_DIRECTORY "${ROOT}/${d}")
    string(APPEND _fail "\n  listed directory missing: ${d}")
  endif()
endforeach()
foreach(f IN LISTS BLT2_SIM_IN_FILES)
  list(FIND BLT2_SIM_OUT_FILES "${f}" _i)
  if(NOT _i EQUAL -1)
    string(APPEND _fail "\n  both IN and OUT: ${f}")
  endif()
endforeach()

# 1. the watched directories
foreach(d IN LISTS BLT2_SIM_WATCHED_DIRS)
  file(GLOB _entries RELATIVE "${ROOT}" LIST_DIRECTORIES true "${ROOT}/${d}/*")
  foreach(e IN LISTS _entries)
    get_filename_component(_name "${e}" NAME)
    if(_name MATCHES "^\\.")   # .DS_Store and the like are not sources
      continue()
    endif()
    if(IS_DIRECTORY "${ROOT}/${e}")
      list(FIND BLT2_SIM_OUT_DIRS "${e}" _i)
      if(_i EQUAL -1)
        string(APPEND _fail "\n  unclassified directory ${e}: add it to BLT2_SIM_OUT_DIRS (and the pin) or list its files")
      endif()
      continue()
    endif()
    list(FIND BLT2_SIM_IN_FILES "${e}" _a)
    list(FIND BLT2_SIM_OUT_FILES "${e}" _b)
    if(_a EQUAL -1 AND _b EQUAL -1)
      string(APPEND _fail "\n  unclassified file ${e}: add it to BLT2_SIM_IN_FILES (it can change the emulated game for the "
                          "same recorded input) or BLT2_SIM_OUT_FILES, with the reason (cmake/blt2_sim_identity.cmake)")
    endif()
  endforeach()
endforeach()

# 3. the whole-directory IN rules cover every file of their directory
foreach(pair "wp2/net_src@\\.(cpp|h)$" "wp2/shim@\\.h$" "wp2/patches@\\.patch$" "wp2/patches-gl@\\.patch$")
  string(REPLACE "@" ";" _p "${pair}")
  list(GET _p 0 _dir)
  list(GET _p 1 _re)
  file(GLOB _entries RELATIVE "${ROOT}" LIST_DIRECTORIES true "${ROOT}/${_dir}/*")
  foreach(e IN LISTS _entries)
    get_filename_component(_name "${e}" NAME)
    if(_name MATCHES "^\\.")
      continue()
    endif()
    if(e STREQUAL "wp2/patches-gl/runner")   # the wp2 runner's own GL patch (not linked into app20; not in the room list either)
      continue()
    endif()
    if(IS_DIRECTORY "${ROOT}/${e}" OR NOT _name MATCHES "${_re}")
      string(APPEND _fail "\n  ${e}: not covered by the IN pattern of ${_dir} (extend BLT2_SIM_IN_GLOBS)")
    endif()
  endforeach()
endforeach()

# 4. app20/ itself
file(GLOB _top RELATIVE "${ROOT}" LIST_DIRECTORIES true "${ROOT}/app20/*")
foreach(e IN LISTS _top)
  get_filename_component(_name "${e}" NAME)
  if(_name MATCHES "^\\.")
    continue()
  endif()
  list(FIND BLT2_SIM_WATCHED_DIRS "${e}" _a)
  if("${e}" STREQUAL "app20/BUILD_STAMP")   # [3.7 Y-WINDOWS] the build number's text file: only in a copied tree (the VM stage) or the public source
    continue()
  endif()
  list(FIND BLT2_SIM_OUT_DIRS "${e}" _b)
  list(FIND BLT2_SIM_OUT_TOP_FILES "${e}" _c)
  if(_a EQUAL -1 AND _b EQUAL -1 AND _c EQUAL -1)
    string(APPEND _fail "\n  unclassified ${e} in app20/: a watched directory, an OUT directory or an OUT file")
  endif()
endforeach()

if(NOT _fail STREQUAL "")
  message(FATAL_ERROR "sim_identity_scope: the simulation identity's file list is out of date:${_fail}")
endif()
blt2_sim_identity_files("${ROOT}" OFF _in)
list(LENGTH _in _n)
message(STATUS "sim_identity_scope: OK (${_n} IN files on a soft build)")
