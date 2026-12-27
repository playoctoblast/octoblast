# blt2_identity.cmake -- STATIC part of the 2.0 network identity v3
# (blt2-2.0/docs/E12_IDENTITY.md; E6-1 fix). Script mode, run on every build
# by the blt2_static_identity target in e6/CMakeLists.txt:
#
#   cmake -DROOT=<e6 dir> -DFILES=<a|b|...> -DCORE_NAME=<melonDS> \
#         -DCORE_COMMIT=<40 hex> -DCORE_DIR=<patched core tree> \
#         -DCORE_PATCHES=<p1|p2|...> -DENGINE_POLICY=<strict|lockstep|lockstep-test> \
#         -DOUT=<header> -P blt2_identity.cmake
#
# The hash covers "blt2-2.0 static identity v3", the core name and pinned
# commit, the engine policy, then per file (relative to ROOT, in the order
# given) its path, LF-normalised byte length and LF-normalised content -- the
# same rules as the 1.0 cmake/wm_net_identity.cmake, so the result does not
# depend on compiler, platform, build or checkout directory or line endings.
#
# Core guard: when CORE_DIR is a git checkout, HEAD must equal CORE_COMMIT and
# the working tree must be exactly the patch series (LF-normalised): the patches
# applied in order to HEAD in a temporary git index equal the working tree, and
# the changed files are the files the patches name. Until 3.6 two patches could
# not share a file (each patch was compared on its own); 0007 changes files of
# 0005 and 0006, so the check is the Switch one (switch20/cmake/
# switch20_identity.cmake). Otherwise the
# build fails, so a binary can never claim a core it does not contain. Without
# git (e.g. a copied tree in the VM) the guard is skipped with a warning; the
# identity still pins commit + patch content.
#
# The header is rewritten only when its content changes, so an unchanged
# identity does not recompile anything.

foreach(v ROOT FILES CORE_NAME CORE_COMMIT CORE_PATCHES ENGINE_POLICY OUT)
  if(NOT DEFINED ${v} OR "${${v}}" STREQUAL "")
    message(FATAL_ERROR "blt2_identity: -D${v}=... missing")
  endif()
endforeach()
if(NOT ENGINE_POLICY MATCHES "^(strict|lockstep|lockstep-test)$")
  message(FATAL_ERROR "blt2_identity: ENGINE_POLICY must be strict, lockstep or lockstep-test, got '${ENGINE_POLICY}'")
endif()
if(NOT CORE_COMMIT MATCHES "^[0-9a-f]+$")
  message(FATAL_ERROR "blt2_identity: CORE_COMMIT must be the full hex commit")
endif()
string(LENGTH "${CORE_COMMIT}" _cl)
if(NOT _cl EQUAL 40)
  message(FATAL_ERROR "blt2_identity: CORE_COMMIT must be the full 40-hex commit")
endif()

string(REPLACE "|" ";" _files "${FILES}")
string(REPLACE "|" ";" _patches "${CORE_PATCHES}")

# ── core guard ──────────────────────────────────────────────────────────
set(_all_files "")
set(_pi 0)
foreach(p IN LISTS _patches)
  if(NOT EXISTS "${ROOT}/${p}")
    message(FATAL_ERROR "blt2_identity: core patch ${ROOT}/${p} not found")
  endif()
  file(READ "${ROOT}/${p}" _b)
  string(REPLACE "\r\n" "\n" _b "${_b}")
  set(_pb_${_pi} "${_b}")
  # the files this patch names ("diff --git a/X b/X")
  string(REGEX MATCHALL "(^|\n)diff --git a/[^ \n]+ b/" _hdrs "${_b}")
  set(_pf_${_pi} "")
  foreach(h IN LISTS _hdrs)
    string(REGEX REPLACE "^\n?diff --git a/([^ \n]+) b/$" "\\1" f "${h}")
    list(APPEND _pf_${_pi} "${f}")
    list(APPEND _all_files "${f}")
  endforeach()
  if("${_pf_${_pi}}" STREQUAL "")
    message(FATAL_ERROR "blt2_identity: core patch ${p} names no file (git diff format expected)")
  endif()
  math(EXPR _pi "${_pi} + 1")
endforeach()
set(_core_verified "no (git unavailable or not a checkout)")
find_program(_git git)
if(_git AND DEFINED CORE_DIR AND EXISTS "${CORE_DIR}/.git")
  execute_process(COMMAND "${_git}" -C "${CORE_DIR}" rev-parse HEAD
                  OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE
                  RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0 OR NOT _head STREQUAL CORE_COMMIT)
    message(FATAL_ERROR "blt2_identity: ${CORE_DIR} HEAD is '${_head}', the identity pins ${CORE_COMMIT}")
  endif()
  # the patches in order, in an index of their own
  set(_idx "${OUT}.guard.index")
  set(_tmp "${OUT}.guard.patch")
  file(REMOVE "${_idx}")
  execute_process(COMMAND ${CMAKE_COMMAND} -E env "GIT_INDEX_FILE=${_idx}" "${_git}" -C "${CORE_DIR}" read-tree HEAD
                  RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "blt2_identity: git read-tree failed in ${CORE_DIR}")
  endif()
  set(_i 0)
  while(_i LESS _pi)
    file(WRITE "${_tmp}" "${_pb_${_i}}")
    execute_process(COMMAND ${CMAKE_COMMAND} -E env "GIT_INDEX_FILE=${_idx}" "${_git}" -C "${CORE_DIR}" apply --cached "${_tmp}"
                    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0)
      list(GET _patches ${_i} _pn)
      file(REMOVE "${_idx}" "${_tmp}")
      message(FATAL_ERROR "blt2_identity: core patch ${_pn} does not apply in order: ${_err}")
    endif()
    math(EXPR _i "${_i} + 1")
  endwhile()
  execute_process(COMMAND ${CMAKE_COMMAND} -E env "GIT_INDEX_FILE=${_idx}" "${_git}" -C "${CORE_DIR}" -c core.quotepath=off
                          -c core.autocrlf=input diff --name-only
                  OUTPUT_VARIABLE _diff RESULT_VARIABLE _rc ERROR_QUIET)
  file(REMOVE "${_idx}" "${_tmp}")
  string(STRIP "${_diff}" _diff)
  if(NOT _rc EQUAL 0 OR NOT _diff STREQUAL "")
    message(FATAL_ERROR "blt2_identity: ${CORE_DIR} differs from ${CORE_COMMIT} + the patch series "
                        "${CORE_PATCHES} in [${_diff}]; refresh the patch series or reset the tree")
  endif()
  # and nothing else changed
  execute_process(COMMAND "${_git}" -C "${CORE_DIR}" -c core.quotepath=off diff HEAD --name-only
                  OUTPUT_VARIABLE _names RESULT_VARIABLE _rc)
  string(REPLACE "\r\n" "\n" _names "${_names}")
  string(STRIP "${_names}" _names)
  string(REPLACE "\n" ";" _names "${_names}")
  list(SORT _names)
  set(_want ${_all_files})
  list(REMOVE_DUPLICATES _want)
  list(SORT _want)
  if(NOT _rc EQUAL 0 OR NOT "${_names}" STREQUAL "${_want}")
    message(FATAL_ERROR "blt2_identity: ${CORE_DIR} changes [${_names}], the patch series "
                        "${CORE_PATCHES} changes [${_want}]; refresh the patch series or reset the tree")
  endif()
  execute_process(COMMAND "${_git}" -C "${CORE_DIR}" status --porcelain --untracked-files=normal -- src
                  OUTPUT_VARIABLE _st RESULT_VARIABLE _rc)
  string(FIND "${_st}" "?? " _untracked)
  if(NOT _untracked EQUAL -1)
    message(FATAL_ERROR "blt2_identity: untracked files in ${CORE_DIR}/src:\n${_st}")
  endif()
  set(_core_verified "yes (HEAD + git diff == patch series)")
else()
  message(WARNING "blt2_identity: core tree ${CORE_DIR} not verified (no git checkout); "
                  "the identity pins ${CORE_COMMIT} + the patch series")
endif()

# ── hash ────────────────────────────────────────────────────────────────
set(acc "blt2-2.0 static identity v3\ncore=${CORE_NAME} ${CORE_COMMIT}\npolicy=${ENGINE_POLICY}\n")
set(n 0)
foreach(f IN LISTS _files)
  if(NOT EXISTS "${ROOT}/${f}")
    message(FATAL_ERROR "blt2_identity: ${ROOT}/${f} not found")
  endif()
  file(READ "${ROOT}/${f}" body)
  string(REPLACE "\r\n" "\n" body "${body}")
  string(LENGTH "${body}" len)
  string(APPEND acc "${f}\n${len}\n${body}\n")
  math(EXPR n "${n} + 1")
endforeach()
string(SHA256 h "${acc}")

set(_hdr "#pragma once\n// generated by e6/cmake/blt2_identity.cmake -- do not edit\n"
         "#define BLT2_STATIC_IDENTITY \"${h}\"\n"
         "#define BLT2_STATIC_IDENTITY_FILES ${n}\n"
         "#define BLT2_CORE_NAME \"${CORE_NAME}\"\n"
         "#define BLT2_CORE_COMMIT \"${CORE_COMMIT}\"\n"
         "#define BLT2_CORE_VERIFIED \"${_core_verified}\"\n"
         "#define BLT2_ENGINE_POLICY_NAME \"${ENGINE_POLICY}\"\n")
string(CONCAT _hdr ${_hdr})
set(_old "")
if(EXISTS "${OUT}")
  file(READ "${OUT}" _old)
endif()
if(NOT _old STREQUAL _hdr)
  file(WRITE "${OUT}" "${_hdr}")
  message(STATUS "blt2 static identity ${h} (${n} files, policy ${ENGINE_POLICY}, core verified: ${_core_verified})")
endif()
