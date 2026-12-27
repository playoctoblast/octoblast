#!/bin/bash
# prepare_core.sh -- (re)create switch20/melonDS-sw: melonDS 906e9eb (cloned
# from ../melonDS-2.0, read only) + wp2/patches/*.patch in name order (the
# whole desktop series, unchanged: PLAN 8.1 ruling 46, one core on every
# platform; 0001-0004 since v2.1, docs/E13_FIX_ADOPTION.md; 0005 the threaded
# soft 2D renderer since v3.1, docs/V31_SW1200.md) +
# switch20/patches/*.patch in name order. switch20/CMakeLists.txt lists the
# same series in the same order and cmake/switch20_identity.cmake verifies the
# tree on every build.
#
# prepare_core.sh --gl (SW-2D S2 Switch, docs/SW2D_S2_SWITCH.md): a SEPARATE
# tree, switch20/melonDS-sw-gl = the same series + wp2/patches-gl/*.patch (the
# GL 2D renderer, applied unchanged: its hunks are disjoint from switch20's)
# + switch20/patches-gl/*.patch if that directory ever holds a Switch-only
# rebase. Only the app20 Switch host's BLT2_RENDERER=gl build uses it
# (app20/host/switch/switch_identity.cmake verifies it); melonDS-sw and every
# default build never see the GL patch.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
CORE="$HERE/melonDS-sw"
GL=0
if [ "${1:-}" = "--gl" ]; then GL=1; CORE="$HERE/melonDS-sw-gl"; fi
COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427
if [ -e "$CORE" ]; then
  echo "prepare_core: $CORE exists; remove it first (rm -rf \"\${CORE:?}\")" >&2
  exit 1
fi
SERIES=("$ROOT"/wp2/patches/*.patch "$HERE"/patches/*.patch)
if [ "$GL" = 1 ]; then
  SERIES+=("$ROOT"/wp2/patches-gl/*.patch)
  for p in "$HERE"/patches-gl/*.patch; do
    if [ -e "$p" ]; then SERIES+=("$p"); fi
  done
fi
git clone -q --no-hardlinks "$ROOT/melonDS-2.0" "$CORE"
git -C "$CORE" checkout -q "$COMMIT"
for p in "${SERIES[@]}"; do
  git -C "$CORE" apply "$p"
  echo "applied $(basename "$p")"
done
git -C "$CORE" status --short
