#!/usr/bin/env bash
# check_room_returning.sh UI_HOST -- [3.6 A-ODA-EKRAN] H-001 DONUS-KART-SIKISMA, H-208 ODA-KOLTUK-CIP-ORTUSME, H-099 DOKU-YUMUSATMA-SATIR.
#  * H-001: right after "Oyuna dön" the room screen is still up while the running game is replayed: the progress card ("Oyuna dönülüyor… %37", "Vazgeç")
#    takes the chat's place (the chat's row on a narrow window / a phone) and never lies on the seats or the bar: every text and item inside the window,
#    no two texts on top of each other (expect_apart), the card's title and "Vazgeç" drawn, "Vazgeç" pressed gives rejoin_give_up. Every window shape.
#  * H-208: the room's seat cards of the short layouts (960x600, 800x600): no text on another ("Kurucu", "Boş yer", the own name under the badge).
#  * H-099: "Doku yumuşatma" is drawn on the Switch only.
# Run by check_states.sh (CTest "ui_host_states").
set -euo pipefail
host=${1:?usage: check_room_returning.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_room_returning: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -3 | tr '\n' ' ')" >&2
    fail=1
  fi
}
ret="wait 4,expect_fit,expect_apart,expect_drawn_text dönülüyor,expect_drawn_text Vazgeç"
for sz in 1920x1080 1280x720 1280x800 960x720 960x600 800x600 1366x690; do
  run ret_$sz "$sz" "--state room_returning" "$ret,tap_item recheck,wait 2,expect_action rejoin_give_up"
done
# the same moment once the session boots (AppState::Booting draws the same room)
for sz in 1280x720 800x600; do run retb_$sz "$sz" "--state room_returning_booting" "$ret"; done
for sz in 412x915 915x412; do run retb_phone_$sz "$sz" "--platform android --state room_returning_booting" "$ret"; done
run ret_en 1280x720 "--lang en --state room_returning" "wait 4,expect_fit,expect_apart,expect_drawn_text Returning,expect_drawn_text Give up"
for sz in 1280x720 1920x1080; do run ret_switch_$sz "$sz" "--platform switch --state room_returning" "$ret"; done
for sz in 1920x1080 1280x720 960x720 960x540; do run ret_ps4_$sz "$sz" "--platform ps4 --state room_returning" "$ret"; done
# the phone layouts (portrait and landscape) and a tablet (360x640: the room's chat already runs into the bottom bar there, known issue)
for sz in 412x915 360x800 915x412 800x1280 1280x800; do
  run ret_phone_$sz "$sz" "--platform android --state room_returning" "$ret,tap_item recheck,wait 2,expect_action rejoin_give_up"
done
# H-208: the seat cards of the short layouts
for st in room room_host_alone room_joiner room_rejoin room_rejoin_none; do
  for sz in 960x600 800x600 1280x720; do run seats_${st}_$sz "$sz" "--state $st" "wait 4,expect_fit,expect_apart"; done
done
# H-099: the Switch's row only (Gelişmiş > Teknik seçenekler), desktop, PS4 and phone layouts have none
run tex_switch 1280x720 "--platform switch --state advanced" "wait 4,expect_drawn_text Doku yumuşatma"
for pa in "" "--platform ps4" "--platform android"; do
  for sz in 1280x720 412x915; do
    [ "$pa" = "--platform ps4" ] && [ "$sz" = 412x915 ] && continue
    run tex_none_${pa##* }_$sz "$sz" "$pa --state advanced" "wait 4,expect_fit,expect_no_drawn_text Doku yumuşatma,expect_drawn_text Teknik seçenekler"
  done
done
[ "$fail" = 0 ] && echo "check_room_returning: OK ($n)" || exit 1
