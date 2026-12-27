#!/usr/bin/env bash
# check_leave_question.sh UI_HOST -- [3.5 UI-KUCUK] (ruling 222) "Odadan çık" of the device that serves a LAN / local-play room closes the room for
# everyone (ODA-KAPAT, ruling 210), so with other players in the room it asks ODA-YETKI's close question first: title "Oda kapansın mı?", the line
# of the lobby ("Odadaki herkes odadan çıkar, oda listeden kalkar.") or of a game ("Oyun herkes için biter. ..."), "Vazgeç" (the default focus) and
# "Kapat" (emits leave_room, which the app turns into the closing leave). B / Vazgeç keeps the room and emits nothing. Reachable by pad, keyboard
# and touch (the card is the shared owner card). No question: alone in the room (a local guest is not another player), a member of a room served
# by another device, an internet room (leaving there is host migration; closing is ODA-YETKI's explicit command). Room screen and Tab menu.
# Run by check_states.sh (CTest "ui_host_states"). Test texts: "ownercard:<n>:leave", "ownercard:title:", "ownercard:line:" (commas as ';').
set -euo pipefail
host=${1:?usage: check_leave_question.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
n=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  n=$((n + 1))
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_leave_question: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
lobby_line="expect_bahis_text ownercard:line:Odadaki herkes odadan çıkar; oda listeden kalkar."
game_line="expect_bahis_text ownercard:line:Oyun herkes için biter. Odadaki herkes odadan çıkar; oda listeden kalkar."
title="expect_bahis_text ownercard:title:Oda kapansın mı?"
for sz in 1280x720 960x720 800x600 1920x1080 640x480; do
  # room screen: A on "Odadan çık" asks (nothing emitted yet), Vazgeç is the focus, "Kapat" emits leave_room
  run room_close_$sz "$sz" "--state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_no_action leave_room,$title,$lobby_line,expect_bahis_text ownercard:3:leave,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
  run room_keep_$sz "$sz" "--state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_focus cancel,a,wait 3,expect_no_action leave_room,expect_no_bahis_text ownercard:3"
  run room_back_$sz "$sz" "--state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_focus cancel,b,wait 3,expect_no_action leave_room,expect_no_bahis_text ownercard:3"
  # Tab menu in a game: the game's line
  run tab_close_$sz "$sz" "--state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_no_action leave_room,$title,$game_line,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
  run tab_keep_$sz "$sz" "--state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_focus cancel,a,wait 3,expect_no_action leave_room,expect_no_action menu_close,expect_no_bahis_text ownercard:3"
  run tab_back_$sz "$sz" "--state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_focus cancel,b,wait 3,expect_no_action leave_room,expect_no_action menu_close"
  # no question: alone (a local guest is not another player), a member of a room served by another device, an internet room's owner
  run room_alone_$sz "$sz" "--state room_lan_host_alone_asks" "wait 4,seek leave_room,wait 3,a,wait 3,expect_action leave_room,expect_no_bahis_text ownercard:3"
  run room_member_$sz "$sz" "--state room_lan_member_leaves" "wait 4,seek leave_room,wait 3,a,wait 3,expect_action leave_room,expect_no_bahis_text ownercard:3"
  run tab_member_$sz "$sz" "--state match_menu_lan_member_leaves" "wait 4,seek m_leave,wait 3,a,wait 3,expect_action leave_room,expect_no_bahis_text ownercard:3"
  run room_internet_$sz "$sz" "--state room_owner_inet" "wait 4,seek leave_room,wait 3,a,wait 3,expect_action leave_room,expect_no_bahis_text ownercard:3"
  run tab_internet_$sz "$sz" "--state match_menu_owner" "wait 4,seek m_leave,wait 3,a,wait 3,expect_action leave_room,expect_no_bahis_text ownercard:3"
done
# touch / mouse (the card's buttons are plain buttons)
run room_tap 1280x720 "--state room_lan_host_asks" "wait 4,tap_item leave_room,wait 4,expect_no_action leave_room,tap_item close,wait 3,expect_action leave_room"
run tab_tap 1280x720 "--state match_menu_lan_host_asks" "wait 4,tap_item m_leave,wait 4,expect_no_action leave_room,tap_item close,wait 3,expect_action leave_room"
run room_tap_keep 1280x720 "--state room_lan_host_asks" "wait 4,tap_item leave_room,wait 4,tap_item cancel,wait 3,expect_no_action leave_room"
# English, the Switch (pad only) and the phone layouts
run english 1280x720 "--lang en --state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_bahis_text ownercard:title:Close the room?,expect_bahis_text ownercard:line:Everyone leaves the room and it disappears from the list.,expect_focus cancel"
run english_tab 1280x720 "--lang en --state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_bahis_text ownercard:line:The game ends for everyone. Everyone leaves the room and it disappears from the list."
run switch 1280x720 "--platform switch --state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
run switch_tab 1280x720 "--platform switch --state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
for sz in 412x915 915x412; do
  run phone_room_$sz "$sz" "--platform android --state room_lan_host_asks" "wait 4,seek leave_room,wait 3,a,wait 4,expect_no_action leave_room,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
  run phone_tab_$sz "$sz" "--platform android --state match_menu_lan_host_asks" "wait 4,seek m_leave,wait 3,a,wait 4,expect_no_action leave_room,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action leave_room"
  run phone_member_$sz "$sz" "--platform android --state room_lan_member_leaves" "wait 4,seek leave_room,wait 3,a,wait 3,expect_action leave_room"
done
[ "$fail" = 0 ] && echo "check_leave_question: OK ($n)" || exit 1
