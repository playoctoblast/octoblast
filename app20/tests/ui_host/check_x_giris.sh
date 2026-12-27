#!/usr/bin/env bash
# check_x_giris.sh UI_HOST -- [3.7 X-GIRIS] (docs/v37/X-GIRIS.md) the screens of joining late:
#   * a member the match started without: ONE button in the bottom bar, "Oyuna katıl" (a free seat) or "İzle" (none, but watchable), the
#     pad's default item, on every window shape; its own seat says "Oyun dışı"; never "Oyuna dön";
#   * the host in the game's own lobby: who is still on the way, after the press the wait and its limit;
#   * a returned player's Tab menu: no "Kontroller", "Oyundan çık".
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_x_giris.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_x_giris: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
no="expect_no_drawn_text Oyuna dön,expect_no_drawn_text Açılıyor"
for sz in 1920x1080 1280x720 960x720 800x600 640x480; do
  run take_$sz "$sz" "--state room_left_out_take" "wait 4,expect_fit,expect_clear left_out_take,expect_drawn_text Oyuna katıl,expect_drawn_text Oyun dışı,$no,expect_focus left_out_take,a,wait 2,expect_action left_out_go"
  run watch_$sz "$sz" "--state room_left_out_watch" "wait 4,expect_fit,expect_clear left_out_watch,expect_drawn_text İzle,$no,tap_item left_out_watch,wait 2,expect_action left_out_go"
  who="Telefon oyuna giriyor" held="Telefon (+2) bekleniyor · 8 sn"
  case $sz in 960x720 | 800x600 | 640x480) who=Telefon held=Telefon ;; esac   # (short lines there)
  run host_$sz "$sz" "--state match_start_wait" "wait 4,expect_fit,expect_drawn_text $who"
  run held_$sz "$sz" "--state match_start_wait_pressed" "wait 4,expect_fit,expect_drawn_text $held"
done
for pf in switch ps4; do
  run ${pf}_take 1280x720 "--platform $pf --state room_left_out_take" "wait 4,expect_fit,expect_focus left_out_take,a,wait 2,expect_action left_out_go"
  run ${pf}_held 1280x720 "--platform $pf --state match_start_wait_pressed" "wait 4,expect_fit,expect_drawn_text Telefon"
done
for sz in 412x915 915x412 800x1280; do
  run phone_take_$sz "$sz" "--platform android --state room_left_out_take" "wait 4,expect_fit,expect_clear left_out_take items,tap_item left_out_take,wait 2,expect_action left_out_go"
  run phone_held_$sz "$sz" "--platform android --state match_start_wait_pressed" "wait 4,expect_fit,expect_drawn_text Telefon"
done
for sz in 1920x1080 1280x720 960x720 800x600; do
  for st in room_left_out_taking room_left_out_taking_booting; do
    run ${st}_$sz "$sz" "--state $st" "wait 4,expect_fit,expect_apart,expect_drawn_text yetişiliyor,expect_drawn_text Vazgeç,expect_drawn_text Oyun dışı,expect_no_drawn_text Odadan çıktı"
  done
done
run phone_taking 412x915 "--platform android --state room_left_out_taking" "wait 4,expect_fit,expect_apart,expect_drawn_text yetişiliyor"
run en_take 1280x720 "--lang en --state room_left_out_take" "wait 4,expect_drawn_text Join the game"
run en_held 1280x720 "--lang en --state match_start_wait_pressed" "wait 4,expect_drawn_text Waiting for"
run menu_returned 1280x720 "--state match_menu_returned_seat" "wait 4,expect_fit,expect_no_drawn_text Kontroller,expect_drawn_text Oyundan çık,expect_no_drawn_text Odadan çık"
[ "$fail" = 0 ] && echo "check_x_giris: OK ($n)" || exit 1
