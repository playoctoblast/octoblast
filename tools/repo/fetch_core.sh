#!/usr/bin/env bash
# fetch_core.sh [DIR] -- create the patched melonDS core the 2.0 builds use.
#
#   melonDS-emu/melonDS @ 906e9ebb27da8c6a715cd7abab4abfe8a8d29427
#   + wp2/patches/*.patch applied in name order (git apply, left uncommitted:
#     the identity guard wp2/cmake/blt2_identity.cmake compares
#     the tree with HEAD + the patches in order). Since v2.1 the series is
#     0001 layer-A seams/H1/run slice, 0002 x86_64 macOS JIT code memory,
#     0003 x64 JIT near skips, 0004 JIT fault handler chain (0003 + 0004 =
#     the E13-1 fix, docs/E13_FIX_ADOPTION.md); since v3.1 also 0005 the
#     threaded soft 2D renderer (SW-1200, docs/V31_SW1200.md; thread count a
#     runtime setting, 0 = the stock path, the default on the desktop);
#     since v3.5 0006 the music / effects gains; since v3.7 0007 the bounds
#     of what a guest program reaches (docs/v37/X-GUVENLIK.md).
#
# DIR defaults to <repo>/melonDS-2.0, which is where wp2/CMakeLists.txt looks
# (BLT2_MELONDS_DIR = wp2/../melonDS-2.0). The Switch core
# (switch20/melonDS-sw) is then made from it by switch20/tools/prepare_core.sh.
#
# Idempotent: an existing DIR at the pinned commit whose patches are already
# applied is left alone; a pristine one gets the patches; one that has only
# the leading patches of the series (made before later ones joined) gets the
# rest; anything else (other commit, foreign local changes, a part of the
# series that is not its leading part) is refused, never overwritten.
#
# Env: MELONDS_URL (default https://github.com/melonDS-emu/melonDS) to clone
# from a mirror or a local checkout that has the commit.
#
# fetch_core.sh --refresh [--gl] [DIR] (3.5 CORE-35): a tree made from an OLDER version of the series (a patch was
# rewritten: CORE-35 rewrote 0004 and 0005) is refused by the default run ("neither applies nor is applied"). With
# --refresh, a tree inside this checkout whose changed files all belong to the series (no untracked files) has those
# files reset to the pinned commit and the whole series applied again. Anything else is still refused.
#
# fetch_core.sh --gl [DIR] (SW-2D S1, docs/SW2D_S1.md): a SEPARATE core tree,
# default <repo>/melonDS-2.0-gl, = the same series + wp2/patches-gl/*.patch
# (the GL 2D renderer patch). Only the GL TEST builds (BLT2_TEST_GLRENDERER,
# sw2d/runner_gl, sw2d/differ) use it; melonDS-2.0 and every default build
# never see the GL patch. Same idempotence and refusal rules.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GL=0
REFRESH=0
if [ "${1:-}" = "--refresh" ]; then REFRESH=1; shift; fi
if [ "${1:-}" = "--gl" ]; then GL=1; shift; fi
if [ "$GL" = 1 ]; then DIR="${1:-$ROOT/melonDS-2.0-gl}"; else DIR="${1:-$ROOT/melonDS-2.0}"; fi
URL="${MELONDS_URL:-https://github.com/melonDS-emu/melonDS}"
COMMIT=906e9ebb27da8c6a715cd7abab4abfe8a8d29427
PATCHES=("$ROOT"/wp2/patches/*.patch)

die() { echo "fetch_core: $*" >&2; exit 1; }
# canonical path of a directory that may not exist yet (its parent resolved): a relative, ../ or symlinked spelling
# of the default tree is refused even before that tree exists (SW-1200 spike F1: `--gl melonDS-2.0` in a fresh
# worktree used to compare the literal string and create the default tree with the GL patch)
canon() {
  if [ -d "$1" ]; then (cd "$1" && pwd -P)
  else local d; d="$(cd "$(dirname "$1")" 2>/dev/null && pwd -P)" || d="$(dirname "$1")"; echo "$d/$(basename "$1")"; fi
}
[ -e "${PATCHES[0]}" ] || die "no patches in $ROOT/wp2/patches"
if [ "$GL" = 1 ]; then
  GLP=("$ROOT"/wp2/patches-gl/*.patch)
  [ -e "${GLP[0]}" ] || die "no patches in $ROOT/wp2/patches-gl"
  # compare canonical paths: a relative or symlinked spelling of the default tree is refused too
  [ "$(canon "$DIR")" != "$(canon "$ROOT/melonDS-2.0")" ] || die "--gl must not use the default core tree $DIR"
  PATCHES+=("${GLP[@]}")
fi

if [ ! -e "$DIR" ]; then
  echo "fetch_core: cloning $URL @ ${COMMIT:0:7} into $DIR"
  mkdir -p "$DIR"
  git -C "$DIR" init -q
  git -C "$DIR" remote add origin "$URL"
  # shallow fetch of exactly the pinned commit; fall back to a full fetch
  if ! git -C "$DIR" fetch -q --depth 1 origin "$COMMIT" 2>/dev/null; then
    echo "fetch_core: shallow fetch by commit refused; fetching full history"
    git -C "$DIR" fetch -q origin
  fi
  git -C "$DIR" -c advice.detachedHead=false checkout -q "$COMMIT"
fi

[ -d "$DIR/.git" ] || die "$DIR exists but is not a git checkout"
head="$(git -C "$DIR" rev-parse HEAD)"
[ "$head" = "$COMMIT" ] || die "$DIR is at $head, expected $COMMIT (remove it or pass another DIR)"
if [ -n "$(git -C "$DIR" ls-files --others --exclude-standard)" ]; then
  die "$DIR has untracked files; refusing to touch it"
fi

# The patches touch disjoint files or disjoint places of a file (0007 changes files of 0005 and 0006, never within
# three lines of their hunks), so each one can be checked on its own:
# forward-applicable = still to do, reverse-applicable = already applied.
# The applied ones must be the leading part of the series in name order: a
# tree made from an older, shorter series (e.g. 0001-0002 before the E13 fix
# 0003-0004 joined) is brought up to date by applying the rest in order.
# Any other mix is refused.
scan() {
  applied=0; todo=0; state=""; stale=""
  for p in "${PATCHES[@]}"; do
    if git -C "$DIR" apply --check "$p" 2>/dev/null; then
      todo=$((todo + 1)); state="${state}t"
    elif git -C "$DIR" apply --reverse --check "$p" 2>/dev/null; then
      applied=$((applied + 1)); state="${state}a"
    else
      stale="$(basename "$p")"; return 1
    fi
  done
}
if ! scan; then
  [ "$REFRESH" = 1 ] || die "$stale neither applies nor is applied in $DIR (foreign changes, or a tree of an older series: fetch_core.sh --refresh)"
  case "$(canon "$DIR")/" in
    "$(cd "$ROOT" && pwd -P)"/*) ;;
    *) die "--refresh: $DIR resolves to $(canon "$DIR"), outside this checkout $ROOT: refusing" ;;
  esac
  series_files="$(sed -n 's|^+++ b/||p' "${PATCHES[@]}" | sort -u)"
  changed=()
  while IFS= read -r f; do
    [ -n "$f" ] || continue
    grep -qxF "$f" <<< "$series_files" || die "--refresh: $DIR changes $f, which no patch of the series names: refusing"
    changed+=("$f")
  done < <(git -C "$DIR" diff --name-only HEAD)
  echo "fetch_core: --refresh: resetting ${#changed[@]} file(s) of an older series in $DIR"
  [ "${#changed[@]}" -eq 0 ] || git -C "$DIR" checkout -q HEAD -- "${changed[@]}"
  scan || die "$stale neither applies nor is applied in $DIR after the reset"
fi
case "$state" in
  *t*a*) die "$DIR has a part of the series applied that is not its leading part (name order, a = applied, t = to do: $state)" ;;
esac
if [ "$todo" -gt 0 ]; then
  # v3.1 (SW-1200 port, risk R2): a worktree's core tree may be a symlink into another checkout (wt/v3-t2 links the
  # main checkout's melonDS-2.0). Completing the series there would change the tree every other line builds from
  # (their core guard then stops every build). Only a tree inside this checkout is ever modified.
  case "$(canon "$DIR")/" in
    "$(cd "$ROOT" && pwd -P)"/*) ;;
    *) die "$DIR resolves to $(canon "$DIR"), outside this checkout $ROOT: refusing to apply patches to a shared tree (remove the link and run again to make a private tree)" ;;
  esac
  if [ "$applied" -gt 0 ]; then
    echo "fetch_core: $DIR has the first $applied of ${#PATCHES[@]} patches; applying the rest"
  fi
  for p in "${PATCHES[@]:$applied}"; do
    git -C "$DIR" apply "$p"
    echo "fetch_core: applied $(basename "$p")"
  done
else
  echo "fetch_core: series already applied (${#PATCHES[@]} patches)"
fi

# Every modified file must belong to the series, nothing else.
want="$(sed -n 's|^+++ b/||p' "${PATCHES[@]}" | sort -u)"
have="$(git -C "$DIR" diff --name-only HEAD | sort -u)"
[ "$want" = "$have" ] || die "modified files differ from the patch series:
--- expected
$want
--- found
$have"
echo "fetch_core: OK $DIR = melonDS ${COMMIT:0:7} + ${#PATCHES[@]} patches"
