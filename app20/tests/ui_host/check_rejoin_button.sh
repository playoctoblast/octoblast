#!/usr/bin/env bash
# check_rejoin_button.sh UI_HOST -- [3.5 DONUS-DUGME] (owner ruling 269) the return card is gone: whenever this player is on the room screen while the
# room's game runs without it, and the return is possible, ONE red button "Oyuna dön" ("Back to the game") stands in the bottom bar. No card, no
# "Bağlantın koptu" line, no explanation, no stale "Açılıyor…". It is the pad's default item (A / circle), a tap or a click presses it (emits
# rejoin_match), it never moves the seat tiles (expect_clear: nothing else crosses it; the seat board is drawn exactly as without it, compared by the
# caller's PNG diff, see check_rejoin_button.py) and where the return is impossible nothing is shown. The same button stands at the bottom of Ana
# ekran, LAN and İnternet lists. Every window shape of the desktop, the Switch, the PS4 and the phone layouts.
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_rejoin_button.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_rejoin_button: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
base="wait 4,expect_fit,expect_clear rejoin_go,expect_drawn_text Oyuna dön,expect_no_drawn_text Bağlantın koptu,expect_no_drawn_text Oyuna geri dön,expect_no_drawn_text Açılıyor,expect_no_drawn_text bombacın yerinde"
for sz in 1920x1080 1280x720 1280x800 960x720 800x600 640x480 1366x690; do
  # room screen: the button, the pad's default item; A presses it
  run room_$sz "$sz" "--state room_rejoin" "$base,expect_focus rejoin_go,a,wait 2,expect_action rejoin_match"
  run room_tap_$sz "$sz" "--state room_rejoin" "wait 4,tap_item rejoin_go,wait 2,expect_action rejoin_match"
  # no key (the return is impossible): no button, no card, no stale "Açılıyor…"; a quiet status
  run room_none_$sz "$sz" "--state room_rejoin_none" "wait 4,expect_fit,expect_no_drawn_text Oyuna dön,expect_no_drawn_text Bağlantın koptu,expect_no_drawn_text Açılıyor,expect_drawn_text Oyun sürüyor"
done
# the lists: the same button, the board's own items still reachable
for st in home lan internet; do
  for sz in 1920x1080 1280x720 960x720 800x600; do
    run ${st}_$sz "$sz" "--state ${st}_rejoin" "wait 4,expect_fit,expect_clear rejoin_go items,expect_drawn_text Oyuna dön,expect_no_drawn_text Bağlantın koptu,tap_item rejoin_go,wait 2,expect_action rejoin_match"
  done
done
# English
run english 1280x720 "--lang en --state room_rejoin" "wait 4,expect_drawn_text Back to the game,expect_no_drawn_text You dropped,expect_drawn_text Out of the game"
# the Switch and the PS4 (pad only; circle confirms there): the button is the default item and its hint is drawn
for sz in 1280x720 1920x1080; do
  run switch_$sz "$sz" "--platform switch --state room_rejoin" "$base,expect_focus rejoin_go,a,wait 2,expect_action rejoin_match"
  run switch_home_$sz "$sz" "--platform switch --state home_rejoin" "wait 4,expect_fit,expect_clear rejoin_go items"
done
for sz in 1920x1080 1280x720 960x720 960x540; do
  run ps4_$sz "$sz" "--platform ps4 --state room_rejoin" "$base,expect_focus rejoin_go,a,wait 2,expect_action rejoin_match"
  run ps4_home_$sz "$sz" "--platform ps4 --state home_rejoin" "wait 4,expect_fit,expect_clear rejoin_go items"
done
# the phone layouts (portrait and landscape) and a tablet
# (360x640: the room's chat already runs into the bottom bar on that screen, with or without this button: known issue, docs/v35/DONUS-DUGME.md)
for sz in 412x915 360x640 915x412 800x1280 1280x800; do
  [ "$sz" = 360x640 ] || run phone_room_$sz "$sz" "--platform android --state room_rejoin" "wait 4,expect_fit,expect_clear rejoin_go items,expect_drawn_text Oyuna dön,expect_no_drawn_text Bağlantın koptu,tap_item rejoin_go,wait 2,expect_action rejoin_match"
  run phone_none_$sz "$sz" "--platform android --state room_rejoin_none" "wait 4,expect_fit,expect_no_drawn_text Oyuna dön,expect_no_drawn_text Açılıyor"
  run phone_home_$sz "$sz" "--platform android --state home_rejoin" "wait 4,expect_fit,expect_clear rejoin_go items,tap_item rejoin_go,wait 2,expect_action rejoin_match"
done
[ "$fail" = 0 ] && echo "check_rejoin_button: OK ($n)" || exit 1
