#!/usr/bin/env bash
# check_doku_standart.sh UI_HOST -- [3.6 B-DOKU-STANDART] ruling 280 (7 Dec 2026): Gelişmiş > "Doku yumuşatma" is shown
# on the Switch ONLY while the selected display filter is Standart (xBRZ, HQx and CRT ignore the setting there). Hidden off the Switch (A-ODA-EKRAN, H-099).
#  * each filter of the Switch fixture (desktop list at 1280x720 and 1920x1080, phone-less: the Switch is always the desktop layout), Turkish and English;
#  * the filter changing while the screen is open ("display_filter NAME" pad step): the row appears / disappears in the next frame;
#  * the d-pad: with the row (Standart) it is the first stop of "Teknik seçenekler", without it that panel starts at cb_auto, and a focus that was on the
#    Doku row when it hid never lands on the hidden row (a neighbour takes it, the cursor stays on an item that is drawn);
#  * the setting's value is kept while the row is hidden (texture_smoothing stays on in the fixtures: switching back to Standart shows "Açık" selected).
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_doku_standart.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_doku_standart: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
show="expect_drawn_text Doku yumuşatma"
hide="expect_no_drawn_text Doku yumuşatma"
for sz in 1280x720 1920x1080; do
  run std_$sz "$sz" "--state advanced_switch" "wait 4,expect_fit,$show,expect_drawn_text Teknik seçenekler"
  for f in xbrz hqx crt; do
    run ${f}_$sz "$sz" "--state advanced_switch_$f" "wait 4,expect_fit,$hide,expect_drawn_text Teknik seçenekler,expect_drawn_text Günlüğü göster"
  done
  run std_en_$sz "$sz" "--lang en --state advanced_switch" "wait 4,expect_fit,expect_drawn_text Texture smoothing"
  run xbrz_en_$sz "$sz" "--lang en --state advanced_switch_xbrz" "wait 4,expect_fit,expect_no_drawn_text Texture smoothing,expect_drawn_text Technical options"
done
# the filter changes while the screen is open
for sz in 1280x720 960x600; do
  run live_hide_$sz "$sz" "--state advanced_switch" "wait 4,$show,display_filter xbrz,wait 1,$hide,expect_fit,display_filter standard,wait 1,$show,expect_fit"
  run live_all_$sz "$sz" "--state advanced_switch" "wait 4,$show,display_filter hqx,wait 1,$hide,display_filter crt,wait 1,$hide,display_filter xbrz,wait 1,$hide,display_filter standard,wait 1,$show"
  run live_show_$sz "$sz" "--state advanced_switch_crt" "wait 4,$hide,display_filter standard,wait 1,$show,expect_fit"
done
# never a Doku row off the Switch, with any filter chosen (the fixture's display.chosen is only the Switch's saved choice)
for pa in "" "--platform ps4" "--platform android" "--platform ios"; do
  run off_switch_${pa##* }_std 1280x720 "$pa --state advanced" "wait 4,$hide"
done
# the d-pad: the Doku row is a stop with Standart (between Geri's column and "Ağ oyununda menüye..."), never with the other filters
run dpad_with_row 1280x720 "--state advanced_switch" "wait 4,seek tex/seg0,wait 3,expect_focus tex/seg0,right,wait 3,expect_focus tex/seg1,down,wait 3,expect_focus cb_auto,up,wait 3,expect_focus tex/seg1"
run dpad_without_row 1280x720 "--state advanced_switch_xbrz" "wait 4,seek cb_auto,wait 3,expect_focus cb_auto,up,wait 3,expect_focus back"
# the cursor was on the Doku row when the filter changed: it moves to the next row ("cb_auto"), never stays on the hidden row, and every key still works
for f in xbrz hqx crt; do
  run focus_leaves_seg0_$f 1280x720 "--state advanced_switch" "wait 4,seek tex/seg0,wait 3,expect_focus tex/seg0,display_filter $f,wait 3,expect_focus cb_auto,expect_focus_visible,up,wait 3,expect_focus back"
  run focus_leaves_seg1_$f 1280x720 "--state advanced_switch" "wait 4,seek tex/seg1,wait 3,expect_focus tex/seg1,display_filter $f,wait 3,expect_focus cb_auto,expect_focus_visible,left,wait 3,expect_focus_visible"
done
run focus_stays_other_row 1280x720 "--state advanced_switch" "wait 4,seek tex/seg0,wait 3,down,wait 3,expect_focus cb_auto,display_filter xbrz,wait 3,expect_focus cb_auto,display_filter standard,wait 3,expect_focus cb_auto"
# the one-column list (a short Switch window, the phone layout of the same screen): same rules
run list_std 800x600 "--state advanced_switch" "wait 4,$show"
run list_xbrz 800x600 "--state advanced_switch_xbrz" "wait 4,expect_fit,$hide"
run list_focus_leaves 800x600 "--state advanced_switch" "wait 4,seek tex/seg0,wait 3,expect_focus tex/seg0,display_filter crt,wait 3,expect_focus cb_auto,expect_focus_visible"
[ "$fail" = 0 ] && echo "check_doku_standart: OK ($n)" || exit 1
