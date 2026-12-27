#!/usr/bin/env bash
# check_build_stamp.sh -- [3.5 SURUM-YAZI] cmake/blt2_build_stamp.cmake in a scratch project, every source of the number:
#   1. a git tree: number = commits behind HEAD, hash = short HEAD; a new commit gives number + 1 after the next configure
#   2. the same commit in another build directory: the same number and hash (every platform builds the same value)
#   3. no git, app20/BUILD_STAMP "N HASH"
#   4. -DBLT2_BUILD_STAMP overrides both
#   5. an unrelated OUTER git repository around the tree is ignored (a source tarball unpacked inside someone's repo)
#   6. nothing at all: empty strings (the main screen then shows the version alone)
# and the number is never part of a file the identity lists hash (the header lives in the build directory only).
# Needs cmake and git; skips (exit 0) without them. Run by tests/ui_host/check_states.sh.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
module="$here/../../cmake/blt2_build_stamp.cmake"
command -v cmake >/dev/null 2>&1 && command -v git >/dev/null 2>&1 || { echo "check_build_stamp: SKIP (no cmake or git)"; exit 0; }
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp:?}"' EXIT
fails=0
mk_tree() {   # DIR : <DIR>/app20/{CMakeLists.txt,cmake/blt2_build_stamp.cmake,x.cpp}
  local d=$1
  mkdir -p "$d/app20/cmake"
  cp "$module" "$d/app20/cmake/"
  cp "$(dirname "$module")/blt2_ui_hooks.cmake" "$d/app20/cmake/"   # [KUCUK-TEMIZLIK 2] the stamp module includes it
  mkdir -p "$d/tools/licences"   # [3.7 V-LISANS] and the licence check, which reads the generated names
  cp "$(dirname "$module")/blt2_licence_check.cmake" "$d/app20/cmake/"
  cp "$(dirname "$module")/../../tools/licences/link_names.cmake" "$d/tools/licences/"
  : > "$d/app20/x.cpp"
  cat > "$d/app20/CMakeLists.txt" <<'CM'
cmake_minimum_required(VERSION 3.16)
project(stamp_probe LANGUAGES CXX)
add_library(probe STATIC x.cpp)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/blt2_build_stamp.cmake)
blt2_build_stamp_setup(probe)
CM
}
git_q() { git -c user.name=t -c user.email=t@example.invalid -c commit.gpgsign=false "$@"; }
header_of() { cat "$1/blt2_build_stamp/blt2_build_stamp.h"; }
conf() {   # DIR BUILD [extra cmake args]
  local d=$1 b=$2
  shift 2
  cmake -S "$d/app20" -B "$b" "$@" >"$b.log" 2>&1 || { cat "$b.log"; echo "FAIL: configure"; fails=$((fails + 1)); }
}
expect() {   # NAME BUILD NUMBER HASH
  local want="#define BLT2_BUILD_NUMBER \"$3\""
  local got; got="$(header_of "$2")"
  if ! grep -qxF "$want" <<< "$got" || ! grep -qxF "#define BLT2_BUILD_HASH \"$4\"" <<< "$got"; then
    echo "FAIL $1: wanted number '$3' hash '$4', header is:"; header_of "$2"; fails=$((fails + 1))
  fi
}

# 1 + 2: git
mk_tree "$tmp/g"
( cd "$tmp/g" && git init -q . && git_q add -A && git_q commit -q -m one && echo a > f && git_q add f && git_q commit -q -m two && echo b > f && git_q commit -q -a -m three )
h3="$(git -C "$tmp/g" rev-parse --short=7 HEAD)"
conf "$tmp/g" "$tmp/b1"
expect "git 3 commits" "$tmp/b1" 3 "$h3"
conf "$tmp/g" "$tmp/b2"
expect "same commit, other build dir" "$tmp/b2" 3 "$h3"
( cd "$tmp/g" && echo c > f && git_q commit -q -a -m four )
h4="$(git -C "$tmp/g" rev-parse --short=7 HEAD)"
cmake --build "$tmp/b1" >"$tmp/b1.build.log" 2>&1 || { cat "$tmp/b1.build.log"; fails=$((fails + 1)); }   # the configure dependency re-runs cmake by itself
expect "a new commit, rebuilt without a manual configure" "$tmp/b1" 4 "$h4"
# 4: override
conf "$tmp/g" "$tmp/b3" "-DBLT2_BUILD_STAMP=777 abc1234"
expect "override" "$tmp/b3" 777 abc1234
conf "$tmp/g" "$tmp/b3b" "-DBLT2_BUILD_STAMP=778"
expect "override, number only" "$tmp/b3b" 778 ""
# 3: no git, BUILD_STAMP
mk_tree "$tmp/n"
echo "555 deadbee" > "$tmp/n/app20/BUILD_STAMP"
conf "$tmp/n" "$tmp/b4"
expect "BUILD_STAMP file" "$tmp/b4" 555 deadbee
# 5: an outer git repo that is not this tree's own
mkdir -p "$tmp/outer"
( cd "$tmp/outer" && git init -q . && echo x > o && git_q add o && git_q commit -q -m outer && echo y > o && git_q commit -q -a -m outer2 )
mk_tree "$tmp/outer/inner"
conf "$tmp/outer/inner" "$tmp/b5"
expect "outer repository ignored" "$tmp/b5" "" ""
echo "321 cafe123" > "$tmp/outer/inner/app20/BUILD_STAMP"
conf "$tmp/outer/inner" "$tmp/b5b"
expect "outer repository ignored, BUILD_STAMP used" "$tmp/b5b" 321 cafe123
# 6: nothing
mk_tree "$tmp/z"
conf "$tmp/z" "$tmp/b6"
expect "nothing" "$tmp/b6" "" ""
if [ "$fails" -ne 0 ]; then echo "check_build_stamp: $fails FAILED" >&2; exit 1; fi
echo "check_build_stamp: OK (git, other build dir, new commit, override, BUILD_STAMP, outer repo, nothing)"
