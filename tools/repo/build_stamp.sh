#!/usr/bin/env bash
# build_stamp.sh [REPO_DIR] -- [3.5 SURUM-YAZI] prints the build stamp of the checked-out commit: "<commit count> <short hash>", the
# same two values app20/cmake/blt2_build_stamp.cmake finds itself in a git tree. For trees that are copied WITHOUT .git (the Windows VM
# stage: app20/tools/windows/build_vm.sh; a source tarball): write the line into app20/BUILD_STAMP of the copy,
#   tools/repo/build_stamp.sh > <copy>/app20/BUILD_STAMP
# so the copy shows the same number as a build made in the git tree. Prints nothing (exit 0) when REPO_DIR is not a git tree.
# [3.7 Y-WINDOWS, U-SURUM-1] A repository that TRACKS app20/BUILD_STAMP (the public source) uses the number written there, as the
# CMake module does.
set -u
dir="${1:-$(cd "$(dirname "$0")/../.." && pwd)}"
n="$(git -C "$dir" rev-list --count HEAD 2>/dev/null)" || exit 0
h="$(git -C "$dir" rev-parse --short=7 HEAD 2>/dev/null)" || exit 0
if git -C "$dir" ls-files --error-unmatch app20/BUILD_STAMP >/dev/null 2>&1; then
  w="$(sed -n '1s/^\([0-9][0-9]*\)\( [0-9a-fA-F]*\)*$/\1/p' "$dir/app20/BUILD_STAMP" 2>/dev/null)"
  [ -z "$w" ] || n=$w
fi
[ -n "$n" ] && [ -n "$h" ] && echo "$n $h"
exit 0
