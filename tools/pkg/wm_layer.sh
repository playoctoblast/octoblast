# wm_layer.sh -- the ONE place where the package scripts' default WM layers A/C live (CLEAN-TAK-1).
#   old   = the derived files wp2/net_src/wm_hle.h, wm_hle.cpp, wm_ds_hle.cpp (owner's Mac only, never in git)
#   clean = wp2/net_src_clean (the clean-room layers; no derived file needed)
# Sourced (it only sets one variable and defines wm_layer_get) by the build scripts that pick the layers for a package;
# CLEAN-TAK-1's report lists them per platform; an explicit BLT2_WM_LAYER=old|clean in the environment always wins, so the old layers stay
# selectable everywhere. [CLEAN-TAK-2] Plain CMake configures (gates, developer trees, the PS4 desk twin) read their default from
# this line too (app20/cmake/blt2_app.cmake, app20/host/switch/CMakeLists.txt, ps4/cmake/ps4_app.cmake) unless -DBLT2_WM_LAYER is
# given. 3.5 ships the clean layers (owner ruling 266, 1 Dec 2026); old stays selectable (BLT2_WM_LAYER=old / -DBLT2_WM_LAYER=old).
BLT2_WM_LAYER_DEFAULT=clean

# wm_layer_get REPO_ROOT -> prints old|clean (BLT2_WM_LAYER if set, else the default above); exit 2 on anything else
wm_layer_get() {
  local v=${BLT2_WM_LAYER:-}
  [ -n "$v" ] || v=$(sed -n 's/^BLT2_WM_LAYER_DEFAULT=\([a-z]*\)$/\1/p' "$1/tools/pkg/wm_layer.sh" | head -1)
  case "$v" in old|clean) printf '%s\n' "$v" ;; *) echo "BLT2_WM_LAYER must be old or clean (got '$v')" >&2; return 2 ;; esac
}
