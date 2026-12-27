# ps4/cmake/ps4_frozen_check.cmake -- PS4-6: the NET_SRC_SHA256 check (and the phase-5a freeze list) for the PS4 app build.
#
# The same two checks the desktop build does (app20/cmake/blt2_app.cmake lines 30-67), run here too so a PS4 build can never
# be made from a network layer somebody edited without recording it:
#   1. every file named in wp2/NET_SRC_SHA256.txt must have exactly that SHA-256 (the list is in git; the three
#      Nintendo-derived files wm_hle.h, wm_hle.cpp and wm_ds_hle.cpp are checked too, so the build also refuses a
#      missing or foreign copy of them);
#   2. when the phase-5a freeze list is available (PS4_FREEZE_LIST, default <repo>/docs/evidence/phase5/build/
#      identity_sources_sha256.txt; local only, so absent in a worktree: pass it from the main checkout), every
#      wp2/{net_src,shim,patches,cmake} file it names must match, with NET_SRC_SHA256.txt winning for net_src (the
#      deliberate v2.2 / 3.x changes recorded there).
# Inputs: PS4_REPO. Optional: PS4_FREEZE_LIST. Sets PS4_FROZEN_CHECKED (the count of files checked).
# [CLEAN-TAK-1] BLT2_WM_LAYER=clean: the three derived files are skipped in both checks (as app20/cmake/blt2_app.cmake does).
set(_ps4_wp2 "${PS4_REPO}/wp2")
set(_ps4_netlist "${_ps4_wp2}/NET_SRC_SHA256.txt")
if(NOT EXISTS "${_ps4_netlist}")
  message(FATAL_ERROR "[blt2][ps4] ${_ps4_netlist} is missing")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_ps4_netlist}")
file(STRINGS "${_ps4_netlist}" _ps4_nlines)
set(_ps4_checked 0)
foreach(_l IN LISTS _ps4_nlines)
  if(_l MATCHES "^([0-9a-f]+)  ([A-Za-z0-9_.]+)$")
    set(_want "${CMAKE_MATCH_1}")
    set(_name "${CMAKE_MATCH_2}")
    set(_ps4_net_want_${_name} "${_want}")
    if(BLT2_WM_LAYER STREQUAL "clean" AND _name MATCHES "^wm_(hle|ds_hle)\\.")
      continue()   # a clean build never reads the old layers' files
    endif()
    if(NOT EXISTS "${_ps4_wp2}/net_src/${_name}")
      message(FATAL_ERROR "[blt2][ps4] wp2/net_src/${_name} is missing (the Nintendo-derived wm_hle.h, wm_hle.cpp and "
                          "wm_ds_hle.cpp are copied from the main checkout, never made here; wp2/NET_SRC_SHA256.txt names it)")
    endif()
    file(SHA256 "${_ps4_wp2}/net_src/${_name}" _got)
    if(NOT _got STREQUAL _want)
      message(FATAL_ERROR "[blt2][ps4] frozen network source changed: wp2/net_src/${_name} (sha256 ${_got}, NET_SRC_SHA256.txt ${_want})")
    endif()
    math(EXPR _ps4_checked "${_ps4_checked} + 1")
  endif()
endforeach()
if(_ps4_checked EQUAL 0)
  message(FATAL_ERROR "[blt2][ps4] ${_ps4_netlist} names no file")
endif()
# every .cpp/.h of net_src must be named in the list (a new file nobody recorded fails here)
file(GLOB _ps4_net_all RELATIVE "${_ps4_wp2}/net_src" "${_ps4_wp2}/net_src/*.cpp" "${_ps4_wp2}/net_src/*.h")
foreach(_f IN LISTS _ps4_net_all)
  if(NOT DEFINED _ps4_net_want_${_f})
    message(FATAL_ERROR "[blt2][ps4] wp2/net_src/${_f} is not named in wp2/NET_SRC_SHA256.txt")
  endif()
endforeach()
message(STATUS "[blt2][ps4] wp2/net_src: ${_ps4_checked} files match wp2/NET_SRC_SHA256.txt")

if(NOT PS4_FREEZE_LIST)
  set(PS4_FREEZE_LIST "${PS4_REPO}/docs/evidence/phase5/build/identity_sources_sha256.txt")
endif()
if(EXISTS "${PS4_FREEZE_LIST}")
  file(STRINGS "${PS4_FREEZE_LIST}" _ps4_flines)
  set(_ps4_fchecked 0)
  foreach(_l IN LISTS _ps4_flines)
    if(_l MATCHES "^([0-9a-f]+)  ((net_src|shim|patches|cmake)/.+)$")
      set(_want "${CMAKE_MATCH_1}")
      set(_rel "${CMAKE_MATCH_2}")
      if(_rel MATCHES "^net_src/(.+)$")
        set(_nf "${CMAKE_MATCH_1}")
        if(DEFINED _ps4_net_want_${_nf})
          set(_want "${_ps4_net_want_${_nf}}")
        endif()
        if(BLT2_WM_LAYER STREQUAL "clean" AND _nf MATCHES "^wm_(hle|ds_hle)\\.")
          continue()
        endif()
      endif()
      file(SHA256 "${_ps4_wp2}/${_rel}" _got)
      if(NOT _got STREQUAL _want)
        message(FATAL_ERROR "[blt2][ps4] frozen wp2 input changed: wp2/${_rel} (sha256 ${_got}, freeze ${_want})")
      endif()
      math(EXPR _ps4_fchecked "${_ps4_fchecked} + 1")
    endif()
  endforeach()
  message(STATUS "[blt2][ps4] ${_ps4_fchecked} frozen wp2 inputs match the phase-5a freeze (${PS4_FREEZE_LIST})")
else()
  message(STATUS "[blt2][ps4] freeze list ${PS4_FREEZE_LIST} not present: the phase-5a check is skipped (pass -DPS4_FREEZE_LIST=<main checkout>/docs/evidence/phase5/build/identity_sources_sha256.txt)")
endif()
set(PS4_FROZEN_CHECKED ${_ps4_checked})
