#!/usr/bin/env bash
# check_and15_filters.sh UI_HOST -- [AND-15] Ayarlar's "Görüntü filtresi" row on the phone (Android kind; MUI_PLATFORM=ios for the
# iOS kind) at the phone sizes, portrait and landscape: with every filter selectable (the OpenGL ES 3.0 filter mode), with one
# choice greyed (a filter measured never to fit on this GPU, present/filter_offer.h: settings_filter_unfit_xbrz), with every
# choice greyed (settings_filter_unfit_all) and without the GL context (settings_filter_unavailable). Checks:
#   * the 48 dp / inside-the-frame layout rules of check_mobile_layout.sh (--layout-check) on all four states;
#   * pad walk: the d-pad reaches every selectable cell and A asks for that filter; the greyed cell takes no focus (a seek to it
#     fails, the cells after it are still reached); with every choice greyed the row takes no focus;
#   * touch: a finger on a selectable cell asks for it; a finger on a greyed cell cannot press it (tap_item refuses a disabled item).
# Run by check_states.sh (CTest "ui_host_states"; a script, not a CTest entry: app20/CMakeLists.txt, an identity input, stays as it is).
set -euo pipefail
host=${1:?usage: check_and15_filters.sh path/to/ui_host}
plat=${MUI_PLATFORM:-android}
sizes=${MUI_SIZES:-360x800 412x915 800x360 915x412}
export SDL_VIDEODRIVER=dummy
out_dir="$(mktemp -d)"
trap 'rm -rf "${out_dir:?}"' EXIT
fail=0
runs=0
# name | state | size | pads | pad script | regexp the output must match ("-" = none) | expect the run to fail (1) or pass (0)
run() {
  local name=$1 st=$2 sz=$3 pads=$4 script=$5 want=$6 expect_fail=${7:-0} out rc=0
  runs=$((runs + 1))
  out=$("$host" --headless --quiet --platform "$plat" --pads "$pads" --state "$st" --size "$sz" --pad "$script" 2>&1) || rc=$?
  if [ "$expect_fail" = 1 ] && [ "$rc" = 0 ]; then
    echo "check_and15_filters: FAIL $name ($st $sz pads $pads): passed, expected a refusal: $(echo "$out" | tail -2 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$expect_fail" = 0 ] && [ "$rc" != 0 ]; then
    echo "check_and15_filters: FAIL $name ($st $sz pads $pads): $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_and15_filters: FAIL $name ($st $sz pads $pads): output lacks /$want/: $(echo "$out" | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
layout() {   # state size
  runs=$((runs + 1))
  if ! "$host" --quiet --platform "$plat" --layout-check --frames 3 --shot "$1" "$2" "$out_dir/x.png" >"$out_dir/log.txt" 2>"$out_dir/err.txt"; then
    echo "check_and15_filters: FAIL layout $1 $2: $(head -4 "$out_dir/err.txt" | tr '\n' ' ')" >&2
    fail=1
  fi
}

for sz in $sizes; do
  for st in settings_filter_phone settings_filter_unfit_xbrz settings_filter_unfit_all settings_filter_unavailable; do
    layout "$st" "$sz"
  done
  # every filter selectable: pad and finger reach each one
  for k in 1 2 3; do
    run pad_seg$k settings_filter_phone "$sz" 1 "wait 4,seek display_filter/seg$k,wait 3,expect_focus display_filter/seg$k,a,wait 4,expect_action set_display_filter=$k" -
    run tap_seg$k settings_filter_phone "$sz" 1 "wait 4,seek display_filter/seg$k,wait 3,tap_item display_filter/seg$k,wait 4,expect_action set_display_filter=$k" -
  done
  # xBRZ greyed: the walk passes over it, A / a finger on CRT still work, xBRZ itself cannot be reached or pressed
  run unfit_walk settings_filter_unfit_xbrz "$sz" 1 "wait 4,seek display_filter/seg2,wait 3,expect_focus display_filter/seg2,a,wait 4,expect_action set_display_filter=2" -
  run unfit_walk_hqx settings_filter_unfit_xbrz "$sz" 1 "wait 4,seek display_filter/seg3,wait 3,expect_focus display_filter/seg3,a,wait 4,expect_action set_display_filter=3" -
  run unfit_seek settings_filter_unfit_xbrz "$sz" 1 "wait 4,seek display_filter/seg1,wait 3,expect_no_action set_display_filter" '\[seek\] display_filter/seg1 FAILED' 
  run unfit_tap settings_filter_unfit_xbrz "$sz" 1 "wait 4,seek display_filter/seg0,wait 3,tap_item display_filter/seg1,wait 4" - 1
  run unfit_tap_hqx settings_filter_unfit_xbrz "$sz" 1 "wait 4,seek display_filter/seg3,wait 3,tap_item display_filter/seg3,wait 4,expect_action set_display_filter=3" -
  # every choice greyed / no GL: the row cannot be used at all
  for st in settings_filter_unfit_all settings_filter_unavailable; do
    run none_seek "$st" "$sz" 1 "wait 4,seek display_filter/seg0,wait 3,expect_no_action set_display_filter" '\[seek\] display_filter/seg0 FAILED' 
    run none_tap "$st" "$sz" 0 "wait 4,tap_item display_filter/seg2,wait 4" - 1
  done
done

if [ "$fail" != 0 ]; then
  echo "check_and15_filters: FAILED ($runs runs)" >&2
  exit 1
fi
echo "check_and15_filters: OK ($runs runs, $plat: $sizes)"
