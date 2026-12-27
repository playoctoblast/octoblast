#!/usr/bin/env bash
# check_bahis_dik.sh UI_HOST -- [3.7 T-BAHIS-DIK] H-507: "Kim kazanır?" on an upright phone / tablet covers nothing while the round runs. Run by
# check_states.sh. The bet stands in the strip as a round button (bahis_btn), a tap opens the pick page as a sheet; nothing of the UI lies on the DS
# picture (`expect_ds_free`). Sideways the card stays in the band and is itself the button. The touch controller's own keys never pick.
#
# States match_bahis_dik_*: a round as the app sends it (the tracker runs, so "Kim kimi?" is offered to the dead player too: the full strip).
# PlaceBet = seat | points << 4 | key << 8 | (bettor slot + 1) << 24 (a guest): Şule (seat 2), 6 alive = 65634; withdrawn = 65567; the guest in seat 3
# on Şule with 5 alive = 67174482.
set -euo pipefail
host=${1:?usage: check_bahis_dik.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy

fail=0
runs=0
run() {   # name "args" script
  local name=$1 args=$2 script=$3 out
  runs=$((runs + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet --force-party $args --pad "$script" 2>&1); then
    echo "check_bahis_dik: FAIL $name: $(echo "$out" | grep -v '^\[sonan\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}

S=match_bahis_dik
for sz in 360x800 393x852 412x915 820x1180; do
  for lang in tr en; do
    for pads in 0 1; do
      a="--platform android --size $sz --lang $lang --pads $pads --layout-check"
      dev=touch
      [ "$pads" = 1 ] && dev=pad
      t="$sz $lang $dev"
      # 1: every state: nothing on the picture, the button at least 48 pt, inside the frame, on no other item or text; later too (no card comes back)
      for st in open own locked out guest guest_only late nofps; do
        run "free $st $t" "$a --state ${S}_$st" "expect match,device $dev,wait 4,expect_ds_free,expect_clear bahis_btn,layout_now,clock 20,wait 3,expect_ds_free,expect_clear bahis_btn"
      done
      run "face $t" "$a --state ${S}_open" "device $dev,wait 3,expect_bahis_text bahisbtn:pick"
      run "face_own $t" "$a --state ${S}_own" "device $dev,wait 3,expect_bahis_text bahisbtn:own:2"
      run "face_locked $t" "$a --state ${S}_locked" "device $dev,wait 3,expect_bahis_text bahisbtn:locked:2"
      run "face_out $t" "$a --state ${S}_out" "device $dev,wait 3,expect_bahis_text bahisbtn:out:2"
      # 2: tap, the sheet, a player: the pick; the sheet closes; the second open shows it; the same player again withdraws it
      run "pick $t" "$a --state ${S}_open" "expect match,device $dev,wait 3,tap_item bahis_btn,wait 4,expect match_menu,layout_now,expect_no_action place_bet,tap_item b_seat2,wait 4,expect_action place_bet=65634,expect match,expect_bahis_text bahisbtn:own:2,expect_ds_free,tap_item bahis_btn,wait 4,expect match_menu,expect_bahis_text 6 p,tap_item b_seat2,wait 4,expect_action place_bet=65567,expect match,expect_bahis_text bahisbtn:pick"
      # 3: Geri, and a tap beside the sheet, go back to the game without a pick
      run "back $t" "$a --state ${S}_open" "device $dev,wait 3,tap_item bahis_btn,wait 4,expect match_menu,tap_item b_back,wait 4,expect match,expect_no_action place_bet,tap_item bahis_btn,wait 4,expect match_menu,tap 60 20,wait 4,expect match,expect_no_action place_bet"
      # 4: a guest's turn (the owner's pick is dead): the guest's value
      run "guest $t" "$a --state ${S}_guest_only" "device $dev,wait 3,tap_item bahis_btn,wait 4,tap_item b_seat2,wait 4,expect_action place_bet=67174482,expect match"
    done
    a="--platform android --size $sz --lang $lang --layout-check"
    # 5: locked / out: the sheet shows the pick and the points, nobody can be picked
    who=puan
    [ "$lang" = en ] && who=points
    for st in locked out; do
      run "show_$st $sz $lang" "$a --pads 0 --state ${S}_$st" "device touch,wait 3,tap_item bahis_btn,wait 4,expect match_menu,layout_now,expect_bahis_text $who,tap_item b_back,wait 4,expect match,expect_no_action place_bet"
    done
    # 6: the touch controller's keys never move a cursor or pick (its D-pad and bomb are the DS's own keys); a pad's do, with one line for the cursor only
    run "touch_keys $sz $lang" "$a --pads 0 --state ${S}_open" "device touch,wait 3,clock 1.0,wait 2,ds 0 right 3,expect_pickcursor none,ds 0 a 3,wait 2,expect_no_action place_bet,ds 0 right 3,ds 0 right 3,ds 0 a 3,expect_no_action place_bet,expect_ds_free"
    run "pad_keys $sz $lang" "$a --pads 1 --state ${S}_open" "device pad,wait 3,clock 1.0,wait 2,expect_no_bahis_text cursorline,ds 0 right 3,expect_pickcursor 1,expect_bahis_text cursorline,ds 0 right 3,ds 0 a 3,expect_action place_bet=65634,clock 7.0,wait 3,expect_pickcursor none,expect_no_bahis_text cursorline,expect_ds_free"
    # 7: the other cards of the place: the own slow mark 5 s, then its icon; the host's question 8 s, then the mark on the menu button (that state also
    # carries a toast whose age stands still here: no expect_ds_free)
    run "slow $sz $lang" "$a --pads 0 --state match_slow_mark_me" "device touch,wait 3,expect_no_bahis_text slowicon,clock 5.5,wait 3,expect_ds_free,expect_bahis_text slowicon:1"
    run "ask $sz $lang" "$a --pads 0 --state match_durum_ask" "device touch,wait 3,expect_drawn_text Bomber5,clock 8.5,wait 3,expect_no_drawn_text Bomber5,expect_bahis_text askmark"
  done
  # 8: alive, or the round decided: no button
  run "alive $sz" "--platform android --size $sz --pads 0 --state match_bahis_alive" "device touch,wait 3,expect_no_bahis_text bahisbtn"
  run "decided $sz" "--platform android --size $sz --pads 0 --state match_bahis_decided" "device touch,wait 3,expect_no_bahis_text bahisbtn"
done
# 9: a real finger (the host's own routers): the strip's button and the sideways card take it, the game gets nothing; the controller's bomb button beside
# the card stays the game's
run rtouch_button "--platform android --size 393x852 --pads 0 --real-input --state ${S}_nofps" "device touch,wait 3,rtouch 237 28,wait 4,expect match_menu,expect_stylus 0,expect_apress 0"
for sz in 800x360:660:120 852x393:700:120 915x412:760:120; do
  IFS=: read -r wh x y <<<"$sz"
  a="--platform android --size $wh --pads 0"
  run "side $wh" "$a --state ${S}_open --lang tr" "device touch,wait 3,expect_bahis_text Seçmek için dokun.,expect_no_bahis_text Bir oyuncuya,expect_no_bahis_text bahisbtn,expect_ds_free,tap_item bahis_card,wait 4,expect match_menu,layout_now,expect_bahis_text Bir oyuncuya dokun.,tap_item b_seat2,wait 4,expect_action place_bet=65634,expect match,expect_bahis_text 6 puan"
  run "side_en $wh" "$a --state ${S}_open --lang en" "device touch,wait 3,expect_bahis_text Tap to pick."
  run "side_finger $wh" "$a --real-input --state ${S}_open" "device touch,wait 3,rtouch $x $y,wait 4,expect match_menu,expect_stylus 0,expect_apress 0"
  run "side_bomb $wh" "$a --real-input --state ${S}_open" "device touch,wait 3,rbomb,wait 4,expect match,expect_apress 1,expect_no_action place_bet"
done
# a Party's tall card reaches over L / R / Y: a finger there is the button's (player 1 may be alive), a finger on the rest of the card opens the page
run side_guest_l "--platform android --size 800x360 --pads 0 --real-input --state ${S}_guest" "device touch,wait 3,rtouch 587 214,wait 4,expect match"
run side_guest_card "--platform android --size 800x360 --pads 0 --real-input --state ${S}_guest" "device touch,wait 3,rtouch 660 110,wait 4,expect match_menu"
# 10: a desktop window: with a band the card is the button, without one the strip has it; the D-pad route is as it was
run desk_band "--platform mac --size 1000x760 --lang tr --state match_bahis_open" "device mouse,wait 3,expect_bahis_text Seçmek için tıkla.,tap_item bahis_card,wait 4,expect match_menu,tap_item b_seat2,wait 4,expect_action place_bet=65634,expect match"
for sz in 640x800 700x800 960x1100; do   # (since 3.7 the smallest Mac / Windows window is 960x540: 960x1100 is a real one)
  run "desk_tall $sz" "--platform mac --size $sz --lang tr --state ${S}_nofps" "device mouse,wait 3,expect_ds_free,expect_clear bahis_btn,tap_item bahis_btn,wait 4,expect match_menu,expect_fit,tap_item b_seat2,wait 4,expect_action place_bet=65634,expect match,expect_bahis_text bahisbtn:own:2"
done
run desk_keys "--platform mac --size 640x800 --state ${S}_nofps" "device keyboard,wait 3,clock 1.0,wait 2,ds 0 right 3,ds 0 right 3,expect_bahis_text cursorline,ds 0 a 3,expect_action place_bet=65634"

if [ "$fail" -ne 0 ]; then
  echo "check_bahis_dik: FAILED ($runs runs)" >&2
  exit 1
fi
echo "check_bahis_dik: OK ($runs runs)"
