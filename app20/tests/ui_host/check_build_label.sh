#!/usr/bin/env bash
# check_build_label.sh UI_HOST -- [3.5 SURUM-YAZI] the version label ("3.5 (1234)") in the bottom right corner of the Ana ekran: on every
# window shape (desktop wide / 960x720 / narrow, Switch, Android and iOS phone portrait + landscape, tablet) and in the main screen's
# states (TR, EN, TEST pill, events line, Octoblast brand) `ui_host --label-check` finds the label drawn, inside the frame, in the
# bottom right corner, overlapping no item and no other text. Run by check_states.sh (a script, not a CTest entry).
# A window too short for the board (its cards reach the label's strip and are cut off by the window anyway) hides the label rather
# than overlap them; that is accepted only on the sizes of `small_ok` below, and nowhere else.
set -euo pipefail
host=${1:?usage: check_build_label.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out="$(mktemp -d)"
trap 'rm -rf "${out:?}"' EXIT
small_ok=" 700x520 640x500 640x360 667x375 "
runs=0
fails=0
hidden=0
check() {   # SIZE ui_host args...
  local sz=$1
  shift
  runs=$((runs + 1))
  if ! "$host" --quiet --label-check --frames 3 --size "$sz" "$@" --shot "$out/x.png" >"$out/log.txt" 2>"$out/err.txt"; then
    fails=$((fails + 1))
    echo "FAIL $sz $*"
    sed 's/^/    /' "$out/err.txt" | sed -n 1,6p
  elif grep -q "label-check\] hidden" "$out/log.txt"; then
    hidden=$((hidden + 1))
    case "$small_ok" in
      *" $sz "*) ;;
      *) fails=$((fails + 1)); echo "FAIL $sz $*: the label is hidden on a size that has room for it" ;;
    esac
  fi
}
states="home home_en home_octoblast home_test_pill home_test_pill_352 home_events home_events_en home_events_test_pill home_events_soon home_events_none home_bios_missing home_menu_sounds_off home_crashed"
for st in $states; do
  for sz in 2560x1440 1920x1080 1366x690 1280x800 1280x720 960x720 800x600 700x520 640x500; do
    check "$sz" --state "$st"
  done
done
for st in home home_switch home_octoblast home_test_pill home_events home_events_test_pill; do
  check 1280x720 --platform switch --state "$st"
done
for plat in android ios; do
  if [ "$plat" = android ]; then
    sizes="360x800 412x915 800x1280 800x360 915x412 1280x800 1920x1200 640x360"
  else
    sizes="393x852 852x393 820x1180 1180x820 667x375"
  fi
  for st in home home_en home_octoblast home_test_pill home_events home_events_test_pill home_bios_missing; do
    for sz in $sizes; do
      check "$sz" --platform "$plat" --state "$st"
    done
  done
done
# the label shows identity.version and the build number of the state (the fixed 1234 here) in digits and punctuation only
for sz in 1280x720 412x915; do
  plat=mac; [ "$sz" = 412x915 ] && plat=android
  runs=$((runs + 1))
  "$host" --quiet --label-check --frames 3 --platform "$plat" --state home --size "$sz" --shot "$out/y.png" >"$out/log.txt" 2>&1 || { fails=$((fails + 1)); echo "FAIL default label $sz"; }
  grep -q "label-check\] ok '2.2.0 (1234)'" "$out/log.txt" || { fails=$((fails + 1)); echo "FAIL expected label text '2.2.0 (1234)' at $sz"; }
done
# an empty identity.build (what the real app passes): the number compiled into this binary (ui/build_stamp.h), or the version alone when the tree
# had neither git nor app20/BUILD_STAMP
printf '{ "base": "home", "identity": { "build": "" } }\n' > "$out/compiled.json"
runs=$((runs + 1))
"$host" --quiet --label-check --frames 3 --state "$out/compiled.json" --size 1280x720 --shot "$out/z.png" >"$out/log.txt" 2>&1 || { fails=$((fails + 1)); echo "FAIL compiled number"; }
grep -Eq "label-check\] ok '2\.2\.0( \([0-9]+\))?'" "$out/log.txt" || { fails=$((fails + 1)); echo "FAIL the compiled number is not digits: $(grep label-check "$out/log.txt")"; }
if [ "$fails" -ne 0 ]; then echo "check_build_label: $fails of $runs runs FAILED" >&2; exit 1; fi
echo "check_build_label: OK ($runs runs, label hidden on $hidden short windows)"
