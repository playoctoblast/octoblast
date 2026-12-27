#!/usr/bin/env bash
# check_oda_yetki.sh UI_HOST -- [3.5 ODA-YETKI] (rulings 213, 214) the owner's powers by controller / keyboard / touch: the room screen's
# "Yönet" on the owner's own seat opens the owner card (one button per player the room can be handed to, "Odayı kapat", "Vazgeç"); a pick
# asks "{isim} oda sahibi olsun mu?" (Vazgeç has the focus, "Devret" emits transfer_host); "Odayı kapat" asks "Oda kapansın mı?" (Vazgeç has
# the focus, "Kapat" emits close_room); B steps back. The Tab menu of a running game has "Odayı kapat" with the same question. A guest, an
# owner on a server without the feature and a LAN room have none of it. Run by check_states.sh (CTest "ui_host_states"). Focus items:
# "owner_manage", "own_<slot>", "close", "give", "cancel", "m_close_room".
set -euo pipefail
host=${1:?usage: check_oda_yetki.sh path/to/ui_host}
export SDL_VIDEODRIVER=dummy
fail=0
run() {   # name | size | ui_host args | pad script
  local name=$1 size=$2 args=$3 script=$4 out
  # shellcheck disable=SC2086
  if ! out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "$script" 2>&1); then
    echo "check_oda_yetki: FAIL $name ($size $args): $(echo "$out" | grep -v '^\[sfx\]' | tail -2 | tr '\n' ' ')" >&2
    fail=1
  fi
}
absent() {   # name | size | ui_host args | item that must not be reachable
  local name=$1 size=$2 args=$3 item=$4 out
  # shellcheck disable=SC2086
  out=$("$host" --headless --quiet $args --size "$size" --time 2 --pad "wait 4,seek $item" 2>&1 || true)
  if grep -q "seek\] $item ok" <<< "$out"; then
    echo "check_oda_yetki: FAIL $name: $item is reachable" >&2
    fail=1
  fi
}
for sz in 1280x720 960x720 800x600 1920x1080; do
  run transfer_$sz "$sz" "--state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,expect_focus own_1,seek own_2,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus give,a,wait 2,expect_action transfer_host"
  run transfer_back_$sz "$sz" "--state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,a,wait 4,expect_focus cancel,b,wait 4,expect_focus own_1,b,wait 3,expect_no_action transfer_host,expect_no_action close_room"
  run close_$sz "$sz" "--state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,seek close,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action close_room"
  run close_cancel_$sz "$sz" "--state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,seek close,wait 3,a,wait 4,expect_focus cancel,a,wait 3,expect_no_action close_room"
  run tab_close_$sz "$sz" "--state match_menu_owner" "wait 4,seek m_close_room,wait 3,a,wait 4,expect_focus cancel,right,wait 3,expect_focus close,a,wait 2,expect_action close_room"
  run tab_close_back_$sz "$sz" "--state match_menu_owner" "wait 4,seek m_close_room,wait 3,a,wait 4,expect_focus cancel,b,wait 3,expect_no_action close_room,expect_no_action menu_close"
done
# phones: the own seat is the target (portrait: the horizontal card; landscape: the small card), and the Tab menu's sheet
for sz in 412x915 915x412; do
  run phone_transfer_$sz "$sz" "--platform android --state room_owner_inet" "wait 4,seek owner_manage,wait 3,a,wait 4,expect_focus own_1,a,wait 4,right,wait 3,expect_focus give,a,wait 2,expect_action transfer_host"
  run phone_tab_close_$sz "$sz" "--platform android --state match_menu_owner" "wait 4,seek m_close_room,wait 3,a,wait 4,right,wait 3,expect_focus close,a,wait 2,expect_action close_room"
done
# none of it for a guest, for a host whose server does not take it (room_private_host: can_close false) or in a guest's Tab menu
absent guest_room 1280x720 "--state room_private_guest" owner_manage
# [3.5 ODA-AT] a host whose server does not take the owner powers: "Yönet" is only the "Oyuncu at" list (no hand-over, no close)
run old_server_room 1280x720 "--state room_private_host" "wait 4,seek owner_manage,wait 3,a,wait 4,expect_focus kick_1,b,wait 3,expect_no_action close_room,expect_no_action transfer_host"
absent guest_tab 1280x720 "--state match_menu" m_close_room
absent old_server_tab 1280x720 "--state match_menu_host" m_close_room
[ "$fail" = 0 ] && echo "check_oda_yetki: OK" || exit 1
