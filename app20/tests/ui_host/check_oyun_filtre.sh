#!/usr/bin/env bash
# check_oyun_filtre.sh UI_HOST -- [3.7 Y-OYUNFILTRE] ruling 379 (OYUNICI-FILTRE): the in-game menu's "Görüntü filtresi" row and its page, on every
# platform and window shape, Turkish and English:
#   * the row sits in the Tab menu of a room, a Parti game, a single game and a viewer of a live room, shows the filter in use, and opens the page;
#   * the page lists exactly what the device offers (the PS4 without its GPU programs: no HQx), opens on the shown choice, and a press asks for that
#     filter with Ayarlar's own action (set_display_filter=0..3); nothing in the menu closes or leaves the match for it;
#   * the greyed, checking, failed and "does not work here" states are those of Ayarlar > Ekran, word for word; a greyed row takes no focus;
#   * B (the PS4's ✕), Esc, the "Geri" row and a finger go back to the menu on its first row; every text and row lies inside the window;
#   * the row's value follows the filter in use.
# Run by check_states.sh.
set -euo pipefail
host=${1:?usage: check_oyun_filtre.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
out_dir="$(mktemp -d)"
trap 'rm -rf "${out_dir:?}"' EXIT
fail=0
n=0
run() {   # name | size | ui_host args | pad script | regexp the output must match ("-" = none) | 1 = the run must fail
  local name=$1 size=$2 args=$3 script=$4 want=${5:--} expect_fail=${6:-0} out rc=0
  n=$((n + 1))
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1) || rc=$?
  if { [ "$expect_fail" = 0 ] && [ "$rc" != 0 ]; } || { [ "$expect_fail" = 1 ] && [ "$rc" = 0 ]; }; then
    echo "check_oyun_filtre: FAIL $name ($size $args) rc $rc: $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
    return
  fi
  if [ "$want" != "-" ] && ! grep -Eq "$want" <<< "$out"; then
    echo "check_oyun_filtre: FAIL $name ($size $args): output lacks /$want/" >&2
    fail=1
  fi
}
layout() {   # platform | state | size: the phone layout rules of check_mobile_layout.sh
  n=$((n + 1))
  if ! "$host" --quiet --platform "$1" --layout-check --frames 3 --shot "$2" "$3" "$out_dir/x.png" > "$out_dir/log.txt" 2> "$out_dir/err.txt"; then
    echo "check_oyun_filtre: FAIL layout $1 $2 $3: $(head -4 "$out_dir/err.txt" | tr '\n' ' ')" >&2
    fail=1
  fi
}
open_page="seek m_filter,wait 3,expect_focus m_filter,a,wait 8"
shapes=(
  "desktop 960x540 -" "desktop 1280x720 -" "desktop 1920x1080 -"
  "switch 1280x720 --platform switch" "switch 1920x1080 --platform switch"
  "ps4 1920x1080 --platform ps4" "ps4 1280x720 --platform ps4"
  "android 360x800 --platform android --pads 1" "android 800x360 --platform android --pads 1" "android 412x915 --platform android --pads 1"
  "ios 360x800 --platform ios --pads 1" "ios 915x412 --platform ios --pads 1"
)
# the tightest shape of every platform takes the whole list; the others the row, every choice, the walk and the longest texts
full=" desktop960x540 switch1280x720 ps41920x1080 android360x800 android800x360 "
for s in "${shapes[@]}"; do
  read -r plat sz extra <<< "$s"
  [ "$extra" = - ] && extra=""
  # the row of every kind of game opens the page; the page's back row returns to the menu (its first row has the focus), the match goes on
  sts="fit_room_all"
  [[ "$full" == *" $plat$sz "* ]] && sts="match_menu match_watch_menu fit_room_all fit_party_8"
  for st in $sts; do
    run "open_$plat" "$sz" "$extra --state $st" "wait 6,$open_page,expect_focus f_standard,expect_drawn_text Görüntü filtresi,expect_drawn_text xBRZ,expect_drawn_text CRT,expect_fit,seek f_back,wait 3,a,wait 8,expect_focus m_resume,expect_no_action menu_close,expect_no_action set_display_filter"
    run "b_back_$plat" "$sz" "$extra --state $st" "wait 6,$open_page,b,wait 8,expect_focus m_resume,expect_no_action menu_close"
  done
  # every other choice by pad and by a finger asks for its filter; the one in use asks for nothing
  run "pad_$plat" "$sz" "$extra --state match_menu_filter_std" "wait 6,expect_focus f_standard,a,wait 8,expect_no_action set_display_filter,seek f_xbrz,wait 3,a,wait 8,expect_action set_display_filter=1,seek f_crt,wait 3,a,wait 8,expect_action set_display_filter=2,seek f_hqx,wait 3,expect_focus_visible,a,wait 8,expect_action set_display_filter=3,expect_no_action menu_close,expect_fit"
  run "tap_$plat" "$sz" "$extra --state match_menu_filter_page" "wait 6,tap_item f_xbrz,wait 8,expect_action set_display_filter=1,seek f_standard,wait 3,tap_item f_standard,wait 8,expect_action set_display_filter=0,seek f_hqx,wait 3,tap_item f_hqx,wait 8,expect_action set_display_filter=3"
  # the whole list, down and up again, always visible
  run "walk_$plat" "$sz" "$extra --state match_menu_filter_failed" "wait 6,down,wait 3,expect_focus f_xbrz,expect_focus_visible,down,wait 3,expect_focus f_crt,expect_focus_visible,down,wait 3,expect_focus f_hqx,expect_focus_visible,down,wait 3,expect_focus f_back,expect_focus_visible,up,wait 3,expect_focus f_hqx,up x3,wait 3,expect_focus f_standard,expect_focus_visible,expect_fit"
  # the states of Ayarlar > Ekran (a phone in landscape scrolls: the note is at the end of the list)
  end="seek f_back,wait 4"
  run "checking_$plat" "$sz" "$extra --state match_menu_filter_checking" "wait 6,expect_focus f_xbrz,$end,expect_drawn_text Deneniyor,expect_fit"
  run "checking_en_$plat" "$sz" "$extra --lang en --state match_menu_filter_checking" "wait 6,$end,expect_drawn_text Testing,expect_drawn_text Display filter,expect_fit"
  run "failed_$plat" "$sz" "$extra --state match_menu_filter_failed" "wait 6,expect_focus f_standard,$end,expect_drawn_text xBRZ açılmadı,expect_fit"
  run "failed_en_$plat" "$sz" "$extra --lang en --state match_menu_filter_failed" "wait 6,$end,expect_drawn_text xBRZ was not turned on,expect_fit"
  [[ "$full" == *" $plat$sz "* ]] || continue
  run "on_$plat" "$sz" "$extra --state match_menu_filter_page" "wait 6,expect_focus f_crt,$end,expect_drawn_text CRT açık (ölçülen 60,expect_fit"
  run "unfit_$plat" "$sz" "$extra --state match_menu_filter_unfit" "wait 6,expect_focus f_standard,down,wait 3,expect_focus f_crt,a,wait 8,expect_action set_display_filter=2"
  run "unfit_seek_$plat" "$sz" "$extra --state match_menu_filter_unfit" "wait 6,seek f_xbrz,wait 3,expect_no_action set_display_filter" '\[seek\] f_xbrz FAILED'
  run "unavailable_$plat" "$sz" "$extra --state match_menu_filter_unavailable" "wait 6,expect_focus f_back,expect_drawn_text bu cihazda çalışmıyor,a,wait 8,expect_focus m_resume,expect_no_action set_display_filter"
done
# the row's own value: the filter in use, also while it is tried
for s in "${shapes[@]}"; do
  read -r plat sz extra <<< "$s"
  [ "$extra" = - ] && extra=""
  run "row_value_$plat" "$sz" "$extra --state match_menu" "wait 6,seek m_filter,wait 3,expect_focus_visible,expect_drawn_text Görüntü filtresi,expect_drawn_text Standart,expect_fit"
  run "row_value_en_$plat" "$sz" "$extra --lang en --state match_menu" "wait 6,seek m_filter,wait 3,expect_drawn_text Display filter,expect_drawn_text Standard,expect_fit"
done
# the Switch names the mode whose value is shown (docked / handheld)
run switch_docked 1920x1080 "--state switch_match_menu_filter_docked" "wait 6,expect_focus f_xbrz,expect_drawn_text Görüntü filtresi (dock),expect_fit"
run switch_hand 1280x720 "--platform switch --state match_menu_filter_std" "wait 6,expect_drawn_text Görüntü filtresi (el),expect_fit"
# the PS4: HQx only with the GPU path; the back hint is the PS4's ✕, no other pad's names (the PS4's own A / B swap is the host's)
run ps4_gpu 1920x1080 "--state ps4_match_menu_filter" "wait 6,expect_drawn_text HQx,seek f_hqx,wait 3,a,wait 8,expect_action set_display_filter=3,expect_no_drawn_text B: geri,expect_no_drawn_text Esc"
run ps4_cpu 1920x1080 "--state ps4_match_menu_filter_cpu" "wait 6,expect_no_drawn_text HQx,seek f_hqx,wait 3,expect_no_action set_display_filter" '\[seek\] f_hqx FAILED'
# keyboard (arrows, Enter, Esc) and mouse on the desktop
run keyboard 1280x720 "--state match_menu" "device keyboard,wait 6,seek m_filter,wait 3,key_enter,wait 8,expect_focus f_standard,key_down,wait 3,expect_focus f_xbrz,key_enter,wait 8,expect_action set_display_filter=1,expect_drawn_text Esc: geri,esc,wait 8,expect_focus m_resume,expect_no_action menu_close"
# the row follows the filter in use, whatever changed it (the watchdog's way back to Standart too)
run live 1280x720 "--state match_menu" "wait 6,expect_drawn_text Standart,display_filter xbrz,wait 6,expect_drawn_text xBRZ,display_filter crt,wait 6,expect_drawn_text CRT,display_filter hqx,wait 6,expect_drawn_text HQx,display_filter standard,wait 6,expect_drawn_text Standart"
# phones: the 48 dp and inside-the-frame rules
for plat in android ios; do
  for sz in 360x800 412x915 800x360 915x412 800x1280; do
    for st in match_menu match_menu_filter_page match_menu_filter_failed match_menu_filter_unavailable; do layout "$plat" "$st" "$sz"; done
  done
done
[ "$fail" = 0 ] && echo "check_oyun_filtre: OK ($n runs)" || exit 1
