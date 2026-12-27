# app20/cmake/switch.cmake -- Nintendo Switch (devkitA64 + libnx + portlib SDL2 2.28.5)
# toolchain and packaging helpers for app20 (docs/U3_PLAN.md §2.1, §5 track D, GÖREV 06).
#
# Can be used both as -DCMAKE_TOOLCHAIN_FILE=app20/cmake/switch.cmake and included from
# app20/host/switch/CMakeLists.txt (or a future top-level app20/CMakeLists.txt hook).
if(NOT DEFINED ENV{DEVKITPRO} OR "$ENV{DEVKITPRO}" STREQUAL "")
  set(ENV{DEVKITPRO} /opt/devkitpro)
endif()
set(DEVKITPRO "$ENV{DEVKITPRO}")

if(NOT NINTENDO_SWITCH)
  include("${DEVKITPRO}/cmake/Switch.cmake")
endif()

# Ensure the linker (switch.specs) sees DEVKITPRO even if the caller did not export it in the shell.
set_property(GLOBAL PROPERTY RULE_LAUNCH_LINK "${CMAKE_COMMAND} -E env DEVKITPRO=${DEVKITPRO}")

# Stages clean romfs assets (background.png, shadow9.png if present, fonts/*.ttf if present;
# never .md or licence files) into OUT_ROMFS_DIR at configure time.
function(blt2_stage_switch_romfs OUT_ROMFS_DIR ASSETS_DIR)
  file(REMOVE_RECURSE "${OUT_ROMFS_DIR}")
  file(MAKE_DIRECTORY "${OUT_ROMFS_DIR}")
  if(EXISTS "${ASSETS_DIR}/background.png")
    file(COPY "${ASSETS_DIR}/background.png" DESTINATION "${OUT_ROMFS_DIR}")
  endif()
  if(EXISTS "${ASSETS_DIR}/shadow9.png")
    file(COPY "${ASSETS_DIR}/shadow9.png" DESTINATION "${OUT_ROMFS_DIR}")
  endif()
  file(GLOB _font_files CONFIGURE_DEPENDS "${ASSETS_DIR}/fonts/*.ttf")
  if(_font_files)
    file(MAKE_DIRECTORY "${OUT_ROMFS_DIR}/fonts")
    foreach(_f IN LISTS _font_files)
      file(COPY "${_f}" DESTINATION "${OUT_ROMFS_DIR}/fonts")
    endforeach()
  endif()
  # [3.7 V-LISANS] romfs:/LICENSES: the GPL text, the third-party notices and the source address travel inside the one-file NRO
  # (package_v3.sh refuses an NRO without them). Optional arguments: the program's name and version for the folder's head lines.
  if(ARGC GREATER 3)
    get_filename_component(_lic_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)
    find_program(BLT2_LICENCE_PYTHON3 python3)
    if(NOT BLT2_LICENCE_PYTHON3)
      message(WARNING "licences: no python3: the NRO gets no romfs:/LICENSES and cannot be packaged")
    else()
      execute_process(COMMAND "${BLT2_LICENCE_PYTHON3}" -I "${_lic_root}/tools/licences/licences.py" stage switch
                              "${OUT_ROMFS_DIR}/LICENSES" --name "${ARGV2}" --version "${ARGV3}"
                      RESULT_VARIABLE _lic_rc OUTPUT_VARIABLE _lic_out ERROR_VARIABLE _lic_out OUTPUT_STRIP_TRAILING_WHITESPACE)
      if(NOT _lic_rc EQUAL 0)
        message(FATAL_ERROR "licences: ${_lic_out}")
      endif()
      message(STATUS "${_lic_out}")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_lic_root}/tools/licences/components.json"
                   "${_lic_root}/tools/licences/licences.py")
    endif()
  endif()
endfunction()

# Switch B1 (docs/SWITCH_B1.md): "BLT2 2.2 Switch" (phase A was "BLT2 2.2 Switch A"). A build directory configured before
# keeps the old cached title: pass -DBLT2_SWITCH_NACP_TITLE="BLT2 2.2 Switch" or configure a fresh one.
set(BLT2_SWITCH_NACP_TITLE "BLT2 2.2 Switch" CACHE STRING "Switch NACP application title (hbmenu)")

# Packages ELF_TARGET into blt2_app20_switch.nro with NACP + ROMFS (Switch B1; phase A's file was blt2_app20_switch_a.nro,
# the README tells to delete it: it writes the same save with older code). An optional third argument names the NRO
# instead (SW-2D S2: the gl and stub builds).
function(blt2_package_switch_app ELF_TARGET ROMFS_DIR)
  set(_nro_name "blt2_app20_switch")
  if(ARGC GREATER 2)
    set(_nro_name "${ARGV2}")
  endif()
  set_target_properties(${ELF_TARGET} PROPERTIES SUFFIX ".elf")

  if(NOT BLT2_SWITCH_NACP_AUTHOR)
    set(BLT2_SWITCH_NACP_AUTHOR "BLT2 Team")   # [v3 polish 1] the v3 channel sets its own (host/switch/CMakeLists.txt)
  endif()
  # [v3 r-host] the v3 channel sets version 3.0 (PLAN 8.1 ruling 78) and the owner's 3.0 icon (ruling 80:
  # app20/assets/icon/octoblast_switch_256.jpg, a 256x256 baseline JPEG) in host/switch/CMakeLists.txt; a 2.x build keeps
  # 2.2.0 and devkitPro's default icon
  if(NOT BLT2_SWITCH_NACP_VERSION)
    set(BLT2_SWITCH_NACP_VERSION "2.2.0")
  endif()
  if(NOT BLT2_SWITCH_NRO_ICON)
    set(BLT2_SWITCH_NRO_ICON "${NX_DEFAULT_ICON}")
  endif()
  if(NOT EXISTS "${BLT2_SWITCH_NRO_ICON}")
    message(FATAL_ERROR "app20 switch: the NRO icon ${BLT2_SWITCH_NRO_ICON} does not exist")
  endif()
  message(STATUS "app20 switch: NACP \"${BLT2_SWITCH_NACP_TITLE}\" by \"${BLT2_SWITCH_NACP_AUTHOR}\", version "
                 "${BLT2_SWITCH_NACP_VERSION}, icon ${BLT2_SWITCH_NRO_ICON}")
  nx_generate_nacp(blt2_app20_switch.nacp
    NAME "${BLT2_SWITCH_NACP_TITLE}"
    AUTHOR "${BLT2_SWITCH_NACP_AUTHOR}"
    VERSION "${BLT2_SWITCH_NACP_VERSION}")
  nx_create_nro(blt2_app20_switch_nro
    TARGET ${ELF_TARGET}
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${_nro_name}.nro"
    NACP blt2_app20_switch.nacp
    ICON "${BLT2_SWITCH_NRO_ICON}"
    ROMFS "${ROMFS_DIR}")
endfunction()
