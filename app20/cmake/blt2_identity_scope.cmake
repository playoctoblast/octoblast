# app20/cmake/blt2_identity_scope.cmake -- the identity-scope hook (docs/U3_PLAN.md 6; PLAN 8.1 ruling 37).
#
# Decision (main session): option R. The network identity of an app20 build hashes
#     session/*  host/*  app/*  + the referenced wp2/net_src, wp2/shim, wp2/patches, the core commit and
#     patch series, this CMakeLists.txt and the identity scripts
# and does NOT hash ui/, assets/ and third_party/imgui: ui/ has no path to emulated state (it only consumes
# UiFrameInput and returns UiActions; key routing and key release live in host/, which IS hashed).
# BLT2_IDENTITY_UI=ON switches to option F (hash those too) without restructuring anything.
#
# What this file does today: computes the app20-owned part of that file set and writes
# ${CMAKE_BINARY_DIR}/identity_manifest.txt ("<sha256>  <path>" per file, sorted) plus a header line naming
# the option. CTest "identity_scope" checks that ui/ assets/ third_party are absent (R) or present (F).
#
# >>> IDENTITY HOOK (track A) <<<
# Replace/extend blt2_write_identity_manifest() with the real identity computation:
#   * append the wp2 references (net_src/*, shim/*.h, patches/*.patch, wp2/CMakeLists.txt, the melonDS core
#     commit from tools/repo/fetch_core.sh) -- referenced IN PLACE, read-only, hash-checked against
#     docs/evidence/phase5/build/identity_sources_sha256.txt;
#   * feed the manifest into the build as the "static identity" (what --print-identity prints) so that the
#     phase-5a package and the app20 package refuse each other (REJECT 4), and docs/E12_IDENTITY.md applies;
#   * keep BLT2_IDENTITY_UI as the only switch for ui/, assets/, third_party/imgui.
# The manifest below is deliberately the full list, not a single hash, so a mismatch can be diffed.
#
# WIRED (track A1, 2026-10-20): the real static identity is computed by cmake/blt2_app.cmake (BLT2_BUILD_APP=ON),
# which runs the frozen wp2/cmake/blt2_identity.cmake in place over the option-R file set (relative to blt2-2.0/;
# the list is written to <build>/identity_files.txt) and generates blt2_static_identity.h for session/;
# `blt2 --print-identity [--engine E]` prints it (CLI mode). This manifest additionally lists the wp2 references
# (as ../wp2/...) so a mismatch can be diffed file by file. CTest identity_scope keeps checking the ui/ scope.
# >>> END IDENTITY HOOK <<<

function(blt2_write_identity_manifest)
  set(root ${CMAKE_CURRENT_SOURCE_DIR})
  set(dirs host session app)
  if(BLT2_IDENTITY_UI)
    list(APPEND dirs ui assets third_party/imgui)
  endif()
  set(files "")
  foreach(d IN LISTS dirs)
    file(GLOB_RECURSE found RELATIVE ${root} CONFIGURE_DEPENDS ${root}/${d}/*)
    list(APPEND files ${found})
  endforeach()
  list(APPEND files CMakeLists.txt cmake/blt2_identity_scope.cmake cmake/blt2_app.cmake)
  list(FILTER files EXCLUDE REGEX "\\.md$")
  list(FILTER files EXCLUDE REGEX "session_stub\\.cpp$")   # the cloud stub is never part of the real binary
  list(FILTER files EXCLUDE REGEX "^(host|session)/switch/")   # G06 fix F13: Switch-only (cmake/blt2_app.cmake)
  # the frozen wp2 references (track A1): present on the owner's Mac; in the cloud the Nintendo-derived three are not
  foreach(pat ../wp2/net_src/*.cpp ../wp2/net_src/*.h ../wp2/shim/*.h ../wp2/patches/*.patch ../wp2/cmake/blt2_identity.cmake)
    file(GLOB found RELATIVE ${root} ${root}/${pat})
    list(APPEND files ${found})
  endforeach()
  list(REMOVE_DUPLICATES files)
  list(SORT files)
  if(BLT2_IDENTITY_UI)
    set(opt "F (ui/, assets/, third_party/imgui hashed)")
  else()
    set(opt "R (ui/, assets/, third_party/imgui NOT hashed)")
  endif()
  set(out "# app20 identity manifest, option ${opt}\n# sha256  path (relative to app20/)\n")
  foreach(f IN LISTS files)
    file(SHA256 ${root}/${f} h)
    string(APPEND out "${h}  ${f}\n")
  endforeach()
  file(WRITE ${CMAKE_BINARY_DIR}/identity_manifest.txt "${out}")
  set(BLT2_IDENTITY_FILES ${files} PARENT_SCOPE)
endfunction()
