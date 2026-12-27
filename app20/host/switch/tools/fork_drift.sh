#!/usr/bin/env bash
# fork_drift.sh [--check|--update] -- [3.5 CILA-SWNET F10] the Switch forks of two session files must not drift unseen.
#
# The Switch build replaces two desktop session files with its own copies (host/switch/CMakeLists.txt):
#   session/save_file.cpp -> session/switch/save_file_switch.cpp     (fsdev's rename rules, SW-A1 backup copy)
#   session/sdl_io.cpp    -> session/switch/sdl_io_switch.cpp        (Switch pad map, voice and menu-sound mix)
# A change of the desktop file that the fork does not get is a Switch-only bug that no desktop test shows (CORE-35: the NRO did
# not link for a missing sdl_is_touch_pad; MUI-2 and MAC-SES touched both files in one stretch). Merging the forks into the
# originals would touch the save and audio code of every platform (the original record F10: M), so this is the guard instead:
# fork_drift.sha256 holds the sha256 of each desktop ORIGINAL as it was when its fork was last compared with it. --check (the
# CTest "switch_fork_drift") fails when an original changed; the fix is to carry the change into the fork when it applies there
# (diff the two files), then run --update and commit the new baseline with it.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
app20=$(cd "$here/../../.." && pwd)
base="$here/fork_drift.sha256"
files=(session/save_file.cpp session/sdl_io.cpp)
forks=(session/switch/save_file_switch.cpp session/switch/sdl_io_switch.cpp)
sum() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | cut -d' ' -f1; else shasum -a 256 "$1" | cut -d' ' -f1; fi; }
mode=${1:---check}
case "$mode" in
  --update)
    : > "$base.tmp"
    for f in "${files[@]}"; do printf '%s  %s\n' "$(sum "$app20/$f")" "$f" >> "$base.tmp"; done
    mv "$base.tmp" "$base"
    echo "fork_drift: baseline written ($base)"
    ;;
  --check)
    fail=0
    for i in "${!files[@]}"; do
      f=${files[$i]}; fk=${forks[$i]}
      [ -f "$app20/$fk" ] || { echo "fork_drift: FAIL the fork $fk is missing" >&2; fail=1; continue; }
      want=$(awk -v f="$f" '$2==f {print $1}' "$base")
      have=$(sum "$app20/$f")
      if [ -z "$want" ]; then echo "fork_drift: FAIL no baseline line for $f" >&2; fail=1
      elif [ "$want" != "$have" ]; then
        echo "fork_drift: FAIL $f changed since its fork $fk was compared with it (baseline ${want:0:12}, now ${have:0:12})." >&2
        echo "  diff app20/$f app20/$fk, carry the change over when it applies on the Switch, then: app20/host/switch/tools/fork_drift.sh --update" >&2
        fail=1
      fi
    done
    [ "$fail" = 0 ] && echo "fork_drift: OK (${#files[@]} originals match the baseline)"
    exit "$fail"
    ;;
  *) echo "usage: fork_drift.sh [--check|--update]" >&2; exit 2 ;;
esac
